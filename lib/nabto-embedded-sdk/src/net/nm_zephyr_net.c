#include "nm_zephyr_net.h"
#include "nm_zephyr_net_udp.h"
#include "nm_zephyr_net_tcp.h"
#include <nn/llist.h>

#include <platform/np_logging.h>
#include <platform/np_util.h>


#include <zephyr/net/socket.h>
// Zephyr sockets use these O_NONBLOCK/F_SETFL values, which differ from the
// host libc values on native_sim (CONFIG_EXTERNAL_LIBC).
#include <zephyr/posix/fcntl.h>
#include <zephyr/net/socket_select.h>

#define LOG NABTO_LOG_MODULE_UDP

/**
 * Helper function declarations
 */
static void build_fd_sets(struct nm_zephyr_net* ctx);
static void network_thread(void* data, void* data2, void* data3);

static int nm_zephyr_net_wait(struct nm_zephyr_net* ctx);

static void nm_zephyr_net_read(struct nm_zephyr_net* ctx, int nfds);

static void add_pipes(struct nm_zephyr_net* ctx);
static void add_sockets(struct nm_zephyr_net* ctx);
static void nm_zephyr_net_remove_closed_sockets(struct nm_zephyr_net* ctx);

// The wakeup pipe and a TCP socket waiting to read and to write.
BUILD_ASSERT(CONFIG_NET_SOCKETS_POLL_MAX >= 3, "Nabto needs CONFIG_NET_SOCKETS_POLL_MAX >= 3");

// How long sockets which did not fit in the poll set wait for their turn.
#define NM_ZEPHYR_NET_POLL_TURN_MS 50

K_THREAD_STACK_ARRAY_DEFINE(nmZephyrNetStacks, CONFIG_NABTO_DEVICE_MAX_INSTANCES, CONFIG_NABTO_NETWORK_THREAD_STACK_SIZE);


/**
 * On some platforms udp sockets can reach a state where they are no longer
 * useable. On these platforms zsock_poll returns an error for the affected
 * socket and the socket must be closed. To ensure continued operation of the
 * platform the socket is later recreated and recv and send operations continue
 * on the new socket. Ofcourse the new socket has changed port numbers etc. for
 * all
 *
 * Platforms: NRF9160
 */
static void socketRecreateTimerExpire(struct k_timer *timer);
static void socketRecreateWorkHandler(struct k_work *work);

/**
 * Api functions start
 */
/**
 * The context must be zero initialized before init is called, deinit and
 * stop_blocking do nothing for a context which was not initialized.
 */
np_error_code nm_zephyr_net_init(struct nm_zephyr_net* ctx)
{
    nn_llist_init(&ctx->udpSockets);
    nn_llist_init(&ctx->tcpSockets);
    nn_llist_init(&ctx->tcpSocketsPendingClose);
    nn_llist_init(&ctx->udpSocketsPendingClose);
    k_mutex_init(&ctx->mutex);
    ctx->stopped = false;
    ctx->running = false;
    ctx->pipefd[0] = -1;
    ctx->pipefd[1] = -1;
    if (zsock_socketpair(AF_LOCAL, SOCK_STREAM, 0, ctx->pipefd) != 0) {
        NABTO_LOG_ERROR(LOG, "Failed to create pipe (%d) %s", errno, strerror(errno));
        ctx->pipefd[0] = -1;
        ctx->pipefd[1] = -1;
        return NABTO_EC_UNKNOWN;
    }
    // Both ends are non-blocking: a notification never blocks while the net
    // mutex is held (if the pipe is full a wakeup is already pending), and
    // the network thread can drain all pending notifications.
    for (int i = 0; i < 2; i++) {
        int flags = zsock_fcntl(ctx->pipefd[i], F_GETFL, 0);
        if (flags < 0 || zsock_fcntl(ctx->pipefd[i], F_SETFL, flags | O_NONBLOCK) < 0) {
            NABTO_LOG_ERROR(LOG, "Failed to make the notification pipe non-blocking");
        }
    }
    ctx->initialized = true;

    k_timer_init(&ctx->socketRecreateTimer, socketRecreateTimerExpire, NULL);
    k_timer_start(&ctx->socketRecreateTimer, K_SECONDS(10), K_SECONDS(10));
    k_work_init(&ctx->socketRecreateWork, socketRecreateWorkHandler);

    return NABTO_EC_OK;
}

void nm_zephyr_net_deinit(struct nm_zephyr_net* ctx)
{
    if (!ctx->initialized) {
        return;
    }
    nm_zephyr_net_stop_blocking(ctx);
    zsock_close(ctx->pipefd[0]);
    zsock_close(ctx->pipefd[1]);
    ctx->initialized = false;
}

np_error_code nm_zephyr_net_run(struct nm_zephyr_net* ctx, int slot)
{
    if (slot < 0 || slot >= CONFIG_NABTO_DEVICE_MAX_INSTANCES) {
        return NABTO_EC_INVALID_ARGUMENT;
    }
    k_tid_t tid = k_thread_create(&ctx->thread, nmZephyrNetStacks[slot],
        K_THREAD_STACK_SIZEOF(nmZephyrNetStacks[slot]), network_thread,
        ctx, NULL, NULL,
        CONFIG_NABTO_NETWORK_THREAD_PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(tid, "nabto_network");
    ctx->running = true;
    return NABTO_EC_OK;
}

void nm_zephyr_net_stop_blocking(struct nm_zephyr_net* ctx)
{
    if (!ctx->initialized) {
        return;
    }
    // Stop the socket recreate timer before its work item is cancelled, as
    // the timer submits the work item.
    k_timer_stop(&ctx->socketRecreateTimer);
    k_work_cancel_sync(&ctx->socketRecreateWork, &ctx->socketRecreateWorkSync);

    nm_zephyr_net_lock(ctx);
    ctx->stopped = true;
    nm_zephyr_net_unlock(ctx);
    nm_zephyr_net_notify(ctx);

    if (ctx->running) {
        k_thread_join(&ctx->thread, K_FOREVER);
        ctx->running = false;
    }
    // Sockets which were destroyed after the last iteration of the poll loop.
    nm_zephyr_net_remove_closed_sockets(ctx);
}

int nm_zephyr_net_wait(struct nm_zephyr_net* ctx)
{
    int nfds;
    build_fd_sets(ctx);

    // Sockets left out of the poll set are polled in the next round.
    int timeout = ctx->pollSetFull ? NM_ZEPHYR_NET_POLL_TURN_MS : INT_MAX;
    nfds = zsock_poll(ctx->pollfds, ctx->usedPollfds, timeout);
    if (nfds < 0) {
        NABTO_LOG_ERROR(LOG, "Error in zsock_poll: (%i), errno (%s)", nfds, strerror(errno));
    } else {
        NABTO_LOG_TRACE(LOG, "zsock_poll returned with %i file descriptors", nfds);
    }
    return nfds;
}

int nm_zephyr_net_timed_wait(struct nm_zephyr_net* ctx, uint32_t ms)
{
    NABTO_LOG_TRACE(LOG, "timed wait %d", ms);
    int nfds;
    build_fd_sets(ctx);
    nfds = zsock_poll(ctx->pollfds, ctx->usedPollfds, ms);
    if (nfds < 0) {
        NABTO_LOG_ERROR(LOG, "Error in select wait: (%i) '%s'", errno, strerror(errno));
    }
    return nfds;
}

/**
 * Dispatch the poll results with the net mutex held, the same mutex the
 * core thread holds when it starts, aborts or destroys socket operations.
 * So an operation is completed either here or by the core thread, never by
 * both, and a buffer given to a read is not written after the read has been
 * aborted.
 *
 * The sockets referenced by pollfdInfo are still allocated: destroyed
 * sockets are moved to a pending close list and only freed by this thread
 * in nm_zephyr_net_remove_closed_sockets.
 */
static void nm_zephyr_net_read(struct nm_zephyr_net* ctx, int nfds)
{
    ARG_UNUSED(nfds);
    nm_zephyr_net_lock(ctx);
    for (size_t i = 0; i < ctx->usedPollfds; i++) {
        struct zsock_pollfd* pollfd = &ctx->pollfds[i];
        struct pollfd_info* info = &ctx->pollfdInfo[i];
        if ((pollfd->revents & (ZSOCK_POLLIN | ZSOCK_POLLOUT | ZSOCK_POLLERR | ZSOCK_POLLHUP | ZSOCK_POLLNVAL)) != 0) {
            if (info->type == NM_ZEPHYR_NET_TYPE_PIPE) {
                char buffer[16];
                while (zsock_recv(pollfd->fd, buffer, sizeof(buffer), 0) > 0) {
                    // drain all pending notifications
                }
            } else if (info->type == NM_ZEPHYR_NET_TYPE_UDP) {
                struct np_udp_socket* s = info->ptr;
                // The socket can have been closed and recreated since the
                // poll set was built.
                if (s->sock == pollfd->fd) {
                    nm_zephyr_net_udp_handle_poll_events(s, pollfd);
                }
            } else if (info->type == NM_ZEPHYR_NET_TYPE_TCP) {
                struct np_tcp_socket* s = info->ptr;
                nm_zephyr_net_tcp_handle_poll_events(s, pollfd);
            }
        }
    }
    nm_zephyr_net_unlock(ctx);
}

/**
 * Helper functions start
 */

void build_fd_sets(struct nm_zephyr_net* ctx)
{
    memset(ctx->pollfds, 0, sizeof(struct zsock_pollfd) * CONFIG_NET_SOCKETS_POLL_MAX);
    memset(ctx->pollfdInfo, 0, sizeof(struct pollfd_info) * CONFIG_NET_SOCKETS_POLL_MAX);

    nm_zephyr_net_lock(ctx);
    add_pipes(ctx);
    add_sockets(ctx);
    nm_zephyr_net_unlock(ctx);
}

void add_pipes(struct nm_zephyr_net* ctx)
{
    // Only the read end is polled, notifications are written to pipefd[1].
    ctx->pollfds[0].fd = ctx->pipefd[0];
    ctx->pollfds[0].events = ZSOCK_POLLIN;
    ctx->pollfdInfo[0].type = NM_ZEPHYR_NET_TYPE_PIPE;
    ctx->usedPollfds = 1;
    ctx->usedPollEvents = 1;
}

static size_t poll_events_needed(const struct zsock_pollfd* pollfd)
{
    return ((pollfd->events & ZSOCK_POLLIN) ? 1 : 0) + ((pollfd->events & ZSOCK_POLLOUT) ? 1 : 0);
}

/**
 * Add a socket to the poll set if it waits for something and fits. Returns
 * false if it did not fit.
 */
static bool add_socket(struct nm_zephyr_net* ctx, enum pollfd_type type, void* ptr)
{
    struct zsock_pollfd pollfd;
    memset(&pollfd, 0, sizeof(pollfd));
    bool wanted;
    if (type == NM_ZEPHYR_NET_TYPE_UDP) {
        wanted = nm_zephyr_net_udp_add_to_poll(ptr, &pollfd);
    } else {
        wanted = nm_zephyr_net_tcp_add_to_poll(ptr, &pollfd);
    }
    if (!wanted) {
        return true;
    }
    size_t events = poll_events_needed(&pollfd);
    if (ctx->usedPollfds >= CONFIG_NET_SOCKETS_POLL_MAX ||
        ctx->usedPollEvents + events > CONFIG_NET_SOCKETS_POLL_MAX) {
        return false;
    }
    ctx->pollfds[ctx->usedPollfds] = pollfd;
    ctx->pollfdInfo[ctx->usedPollfds].type = type;
    ctx->pollfdInfo[ctx->usedPollfds].ptr = ptr;
    ctx->usedPollfds++;
    ctx->usedPollEvents += events;
    return true;
}

struct add_round {
    size_t index;
    size_t first;
    bool wrapped;
    bool full;
    size_t firstLeftOut;
};

static void visit_socket(struct nm_zephyr_net* ctx, struct add_round* round, enum pollfd_type type, void* ptr)
{
    // The first pass takes the sockets from round->first, the second pass
    // the ones before it.
    bool inPass = round->wrapped ? (round->index < round->first) : (round->index >= round->first);
    if (inPass && !add_socket(ctx, type, ptr) && !round->full) {
        round->full = true;
        round->firstLeftOut = round->index;
    }
    round->index++;
}

static void visit_sockets(struct nm_zephyr_net* ctx, struct add_round* round)
{
    round->index = 0;
    struct np_udp_socket* udp;
    NN_LLIST_FOREACH(udp, &ctx->udpSockets)
    {
        if (udp->state == NM_ZEPHYR_UDP_SOCKET_STATE_BOUND) {
            visit_socket(ctx, round, NM_ZEPHYR_NET_TYPE_UDP, udp);
        }
    }
    struct np_tcp_socket* tcp;
    NN_LLIST_FOREACH(tcp, &ctx->tcpSockets)
    {
        visit_socket(ctx, round, NM_ZEPHYR_NET_TYPE_TCP, tcp);
    }
}

/**
 * Add the sockets which wait for something to the poll set, as many as
 * zsock_poll allows. If they do not all fit, they are polled in turns: the
 * next poll set starts with the first socket left out, so no socket stalls.
 * Called with the net mutex held.
 */
static void add_sockets(struct nm_zephyr_net* ctx)
{
    struct add_round round;
    memset(&round, 0, sizeof(round));
    round.first = ctx->pollStart;

    visit_sockets(ctx, &round);
    size_t count = round.index;
    if (round.first > 0) {
        round.wrapped = true;
        visit_sockets(ctx, &round);
    }

    ctx->pollSetFull = round.full;
    if (round.full) {
        ctx->pollStart = round.firstLeftOut;
        if (!ctx->pollLimitLogged) {
            ctx->pollLimitLogged = true;
            NABTO_LOG_WARN(LOG, "CONFIG_NET_SOCKETS_POLL_MAX (%d) is too low to poll all %d sockets at once, they are polled in turns",
                           CONFIG_NET_SOCKETS_POLL_MAX, (int)count);
        }
    } else {
        ctx->pollStart = 0;
    }
}

/**
 * Free sockets which have been destroyed. Only the network thread frees
 * sockets (and stop_blocking, after the thread has exited), so a socket is
 * never freed while the poll loop references it.
 */
static void nm_zephyr_net_remove_closed_sockets(struct nm_zephyr_net* ctx)
{
    // The core thread appends to the pending close lists under the mutex.
    nm_zephyr_net_lock(ctx);
    struct nn_llist_iterator it = nn_llist_begin(&ctx->tcpSocketsPendingClose);
    while ( !nn_llist_is_end(&it) ) {
        struct np_tcp_socket* tcpSocket = nn_llist_get_item(&it);
        struct nn_llist_iterator current = it;
        nn_llist_next(&it);
        nn_llist_erase(&current);
        nm_zephyr_net_tcp_socket_free_from_poll_loop(tcpSocket);
    }
    it = nn_llist_begin(&ctx->udpSocketsPendingClose);
    while ( !nn_llist_is_end(&it) ) {
        struct np_udp_socket* udpSocket = nn_llist_get_item(&it);
        struct nn_llist_iterator current = it;
        nn_llist_next(&it);
        nn_llist_erase(&current);
        nm_zephyr_net_udp_socket_free_from_poll_loop(udpSocket);
    }
    nm_zephyr_net_unlock(ctx);
}

void nm_zephyr_net_notify(struct nm_zephyr_net* ctx)
{
    (void)zsock_send(ctx->pipefd[1], "1", 1, 0);
}

np_error_code nm_zephyr_net_down(struct nm_zephyr_net* ctx)
{
    np_error_code retEc = NABTO_EC_OK;
    nm_zephyr_net_lock(ctx);
    struct np_udp_socket* s;
    NN_LLIST_FOREACH(s, &ctx->udpSockets)
    {
        np_error_code ec = nm_zephyr_net_udp_down(s);
        if (ec != NABTO_EC_OK) {
            NABTO_LOG_ERROR(LOG, "Cannot bring the socket down");
            retEc = ec;
        }
    }
    nm_zephyr_net_unlock(ctx);
    return retEc;
}

np_error_code nm_zephyr_net_up(struct nm_zephyr_net* ctx)
{
    NABTO_LOG_TRACE(LOG, "nm_zephyr_net_up called");
    np_error_code retEc = NABTO_EC_OK;
    nm_zephyr_net_lock(ctx);
    struct np_udp_socket* s;
    NN_LLIST_FOREACH(s, &ctx->udpSockets)
    {
        np_error_code ec = nm_zephyr_net_udp_up(ctx, s);
        if (ec != NABTO_EC_OK) {
            NABTO_LOG_ERROR(LOG, "Cannot bring the socket up");
            retEc = ec;
        }
    }
    nm_zephyr_net_unlock(ctx);
    return retEc;
}

void network_thread(void* data, void* data2, void* data3)
{
    k_thread_name_set(NULL, "network_thread");

    struct nm_zephyr_net* ctx = data;
    while(true) {
        int nfds;
        nm_zephyr_net_lock(ctx);
        bool stopped = ctx->stopped;
        nm_zephyr_net_unlock(ctx);
        nm_zephyr_net_remove_closed_sockets(ctx);
        if (stopped) {
            return;
        } else {
            // Wait for events.
            nfds = nm_zephyr_net_wait(ctx);
            if (nfds > 0) {
                nm_zephyr_net_read(ctx, nfds);
            } else if (nfds < 0) {
                k_sleep(K_MSEC(1000));
            }

        }
    }
}

static void socketRecreateTimerExpire(struct k_timer *timer)
{
    struct nm_zephyr_net *net =
		CONTAINER_OF(timer, struct nm_zephyr_net, socketRecreateTimer);
    k_work_submit(&net->socketRecreateWork);
}

static void socketRecreateWorkHandler(struct k_work *work)
{
    struct nm_zephyr_net *net =
		CONTAINER_OF(work, struct nm_zephyr_net, socketRecreateWork);
    nm_zephyr_net_up(net);
}

void nm_zephyr_net_lock(struct nm_zephyr_net* ctx)
{
    k_mutex_lock(&ctx->mutex, K_FOREVER);
}

void nm_zephyr_net_unlock(struct nm_zephyr_net* ctx)
{
    k_mutex_unlock(&ctx->mutex);
}
