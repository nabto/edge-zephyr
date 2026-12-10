#ifndef nm_zephyr_net_H
#define nm_zephyr_net_H

#include <platform/np_types.h>
#include <platform/np_platform.h>
#include <api/nabto_device_threads.h>

#include <nn/llist.h>

#include <zephyr/kernel.h>
#include <zephyr/net/socket_select.h>
#include <zephyr/net/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The address families the UDP sockets use.
 *
 * With IPv4 and IPv6 both enabled, one IPv6 socket reaches both families if
 * the stack maps IPv4 onto IPv6 sockets: the host's stack under NSOS, or
 * Zephyr's own with CONFIG_NET_IPV4_MAPPING_TO_IPV6. Otherwise the sockets
 * are IPv4 if IPv4 is enabled, else IPv6. If an IPv6 socket cannot be
 * created at run time, e.g. on a host without IPv6, an IPv4 socket is used.
 */
#define NM_ZEPHYR_UDP_DUAL_STACK                                     \
    (IS_ENABLED(CONFIG_NET_IPV4) && IS_ENABLED(CONFIG_NET_IPV6) &&   \
     (IS_ENABLED(CONFIG_NET_NATIVE_OFFLOADED_SOCKETS) ||             \
      IS_ENABLED(CONFIG_NET_IPV4_MAPPING_TO_IPV6)))
#define NM_ZEPHYR_UDP_IPV6                                           \
    (IS_ENABLED(CONFIG_NET_IPV6) &&                                  \
     (NM_ZEPHYR_UDP_DUAL_STACK || !IS_ENABLED(CONFIG_NET_IPV4)))


struct nm_zephyr_net_udp_recv_wait_context {
    struct np_completion_event* completionEvent;
};

/**
 * Initially an udp socket is in the NEW state. When the bind function is called
 * the socket either goes to DOWN or BOUND dependending on the state of the
 * network. If the network is down the state switches to DOWN. When the
 * nm_zephyr_net_up function is called the system tries to bring all the sockets
 * in the DOWN state back up. When nm_zephyr_net_down is called, all sockets in
 * the BOUND state is closed and the state switches to DOWN.
 */
enum nm_zephyr_udp_socket_state
{
    NM_ZEPHYR_UDP_SOCKET_STATE_NEW,
    NM_ZEPHYR_UDP_SOCKET_STATE_DOWN,
    NM_ZEPHYR_UDP_SOCKET_STATE_BOUND,
    NM_ZEPHYR_UDP_SOCKET_STATE_ABORTED,
};

struct np_udp_socket {
    struct nm_zephyr_net* selectCtx;
    int sock;
    // The port the socket is bound to, used to bind it again when the
    // network comes back up.
    uint16_t port;
    enum np_ip_address_type type;
    // True for mDNS sockets, which are bound to the mDNS port and joined to
    // the mDNS multicast group.
    bool mdns;

    struct nn_llist_node udpSocketsNode;
    enum nm_zephyr_udp_socket_state state;
    struct nm_zephyr_net_udp_recv_wait_context recv;
};

struct nm_zephyr_net_tcp_connect_context {
    struct np_completion_event* completionEvent;
};

struct nm_zephyr_net_tcp_write_context {
    struct np_completion_event* completionEvent;
    const void* data;
    size_t dataLength;
};

struct nm_zephyr_net_tcp_read_context {
    struct np_completion_event* completionEvent;
    void* buffer;
    size_t bufferSize;
    size_t* readLength;
};

struct np_tcp_socket {
    struct nn_llist_node tcpSocketsNode;
    struct nm_zephyr_net* selectCtx;
    int fd;

    struct nm_zephyr_net_tcp_connect_context connect;
    struct nm_zephyr_net_tcp_write_context write;
    struct nm_zephyr_net_tcp_read_context read;

    bool destroyed;
    bool aborted;
};



enum pollfd_type {
    NM_ZEPHYR_NET_TYPE_UDP,
    NM_ZEPHYR_NET_TYPE_TCP,
    NM_ZEPHYR_NET_TYPE_PIPE
};

struct pollfd_info
{
    enum pollfd_type type;
    void* ptr;
};

struct nm_zephyr_net {
    struct zsock_pollfd pollfds[CONFIG_NET_SOCKETS_POLL_MAX];
    struct pollfd_info pollfdInfo[CONFIG_NET_SOCKETS_POLL_MAX];
    size_t usedPollfds;
    // zsock_poll takes at most CONFIG_NET_SOCKETS_POLL_MAX events, where
    // POLLIN and POLLOUT on a socket count as one each.
    size_t usedPollEvents;
    // True if some sockets did not fit in the poll set. They are then polled
    // in turns: the next poll set starts with the first socket left out.
    bool pollSetFull;
    size_t pollStart;
    bool pollLimitLogged;

    int pipefd[2];
    struct nn_llist udpSockets;
    struct nn_llist tcpSockets;
    // We cannot close or free a socket which is in use by poll, so destroyed
    // sockets are moved to these lists and freed by the network thread.
    struct nn_llist tcpSocketsPendingClose;
    struct nn_llist udpSocketsPendingClose;

    struct k_thread thread;
    // Protects the socket lists and all state of the sockets, including
    // their pending completion events. Held by the core thread in every
    // np_udp and np_tcp function and by the network thread while it
    // dispatches poll results. Completion events are resolved with it held,
    // which only posts an event. Lock order: core mutex, net mutex, event
    // queue mutex.
    struct k_mutex mutex;
    bool initialized;
    bool stopped;
    bool running;
    struct k_timer socketRecreateTimer;
    struct k_work socketRecreateWork;
    struct k_work_sync socketRecreateWorkSync;
};

/**
 * Functions used from the API
 */
np_error_code nm_zephyr_net_init(struct nm_zephyr_net* ctx);
void nm_zephyr_net_deinit(struct nm_zephyr_net* ctx);

/**
 * Start the network thread on the stack belonging to the given instance slot,
 * see nabto_instance_slot_zephyr.h.
 */
np_error_code nm_zephyr_net_run(struct nm_zephyr_net* ctx, int slot);

/**
 * Stop the socket recreate timer and the network thread, and wait for the
 * thread to exit. No socket operation is completed after this returns.
 */
void nm_zephyr_net_stop_blocking(struct nm_zephyr_net* ctx);



/**
 * When the zephyr network is up call this function. On some platforms a udp
 * socket can return the ENETDOWN error which is unrecoverable and needs to
 * result in a new socket to be created.
 *
 * nm_zephyr_net_up is used to signal that the network is back up.
 */
np_error_code nm_zephyr_net_up(struct nm_zephyr_net *ctx);
np_error_code nm_zephyr_net_down(struct nm_zephyr_net *ctx);


void nm_zephyr_net_lock(struct nm_zephyr_net* ctx);
void nm_zephyr_net_unlock(struct nm_zephyr_net* ctx);

/**
 * Functions only used internally in the module
 */

// notify select that something has changed in the filedescriptor sets
void nm_zephyr_net_notify(struct nm_zephyr_net* ctx);

/**
 * Get implementations for the implemented modules.
 */

/**
 * Get an object implementing the udp interface.
 */
struct np_udp nm_zephyr_net_udp_get_impl(struct nm_zephyr_net* ctx);

/**
 * Get an object implementing the tcp interface.
 */
struct np_tcp nm_zephyr_net_tcp_get_impl(struct nm_zephyr_net* ctx);

/**
 * Get an object implementing the local ip interface
 */
struct np_local_ip nm_zephyr_net_local_ip_get_impl(struct nm_zephyr_net* ctx);


#ifdef __cplusplus
} //extern "C"
#endif

#endif // nm_zephyr_net_H
