#include "nm_zephyr_net_mdns_udp_bind.h"
#include "nm_zephyr_net_udp.h"

#include <platform/np_logging.h>
#include <platform/np_util.h>
#include <platform/np_completion_event.h>

#include <modules/mdns/nm_mdns_udp_bind.h>

#include <zephyr/net/socket.h>
#include <zephyr/net/net_if.h>

#include <errno.h>
#include <string.h>

#define LOG NABTO_LOG_MODULE_UDP

#define NM_ZEPHYR_MDNS_PORT 5353

static void nm_zephyr_net_async_bind_mdns_ipv4(struct np_udp_socket* sock, struct np_completion_event* completionEvent);
static void nm_zephyr_net_async_bind_mdns_ipv6(struct np_udp_socket* sock, struct np_completion_event* completionEvent);
static np_error_code bind_mdns_ec(struct np_udp_socket* sock, enum np_ip_address_type type);
static bool bind_mdns_port(int sock, enum np_ip_address_type type);
static size_t join_mdns_group(int sock, enum np_ip_address_type type);

static struct nm_mdns_udp_bind_functions module = {
    .async_bind_mdns_ipv4 = &nm_zephyr_net_async_bind_mdns_ipv4,
    .async_bind_mdns_ipv6 = &nm_zephyr_net_async_bind_mdns_ipv6
};

struct nm_mdns_udp_bind nm_zephyr_net_mdns_udp_bind_get_impl(struct nm_zephyr_net* ctx)
{
    struct nm_mdns_udp_bind obj;
    obj.mptr = &module;
    obj.data = ctx;
    return obj;
}

void nm_zephyr_net_async_bind_mdns_ipv4(struct np_udp_socket* sock, struct np_completion_event* completionEvent)
{
    nm_zephyr_net_lock(sock->selectCtx);
    np_error_code ec = bind_mdns_ec(sock, NABTO_IPV4);
    np_completion_event_resolve(completionEvent, ec);
    nm_zephyr_net_unlock(sock->selectCtx);
    nm_zephyr_net_notify(sock->selectCtx);
}

void nm_zephyr_net_async_bind_mdns_ipv6(struct np_udp_socket* sock, struct np_completion_event* completionEvent)
{
    nm_zephyr_net_lock(sock->selectCtx);
    np_error_code ec = bind_mdns_ec(sock, NABTO_IPV6);
    np_completion_event_resolve(completionEvent, ec);
    nm_zephyr_net_unlock(sock->selectCtx);
    nm_zephyr_net_notify(sock->selectCtx);
}

np_error_code nm_zephyr_net_mdns_rebind(struct np_udp_socket* sock)
{
    return bind_mdns_ec(sock, sock->type);
}

/**
 * Called with the net mutex held.
 */
static np_error_code bind_mdns_ec(struct np_udp_socket* sock, enum np_ip_address_type type)
{
    if (sock->state == NM_ZEPHYR_UDP_SOCKET_STATE_ABORTED) {
        NABTO_LOG_ERROR(LOG, "bind called on aborted socket");
        return NABTO_EC_ABORTED;
    }

    int fd = nm_zephyr_net_udp_nonblocking_socket(type == NABTO_IPV6 ? AF_INET6 : AF_INET, SOCK_DGRAM);
    if (fd == -1) {
        return NABTO_EC_UDP_SOCKET_CREATION_ERROR;
    }

    if (!bind_mdns_port(fd, type)) {
        zsock_close(fd);
        return NABTO_EC_UDP_SOCKET_CREATION_ERROR;
    }

    // Without a joined group the socket receives no queries.
    if (join_mdns_group(fd, type) == 0) {
        NABTO_LOG_ERROR(LOG, "Could not join the %s mDNS group on any network interface",
                        type == NABTO_IPV6 ? "IPv6" : "IPv4");
        zsock_close(fd);
        return NABTO_EC_UDP_SOCKET_CREATION_ERROR;
    }

    sock->sock = fd;
    sock->type = type;
    sock->port = NM_ZEPHYR_MDNS_PORT;
    // The socket is bound like any other, and must be bound the mDNS way
    // again if the network goes down and comes back.
    sock->mdns = true;
    sock->state = NM_ZEPHYR_UDP_SOCKET_STATE_BOUND;
    return NABTO_EC_OK;
}

static bool bind_mdns_port(int sock, enum np_ip_address_type type)
{
    int one = 1;
    // Other mDNS responders on the device may use the port too.
    if (zsock_setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0) {
        NABTO_LOG_ERROR(LOG, "Cannot set SO_REUSEADDR on the mDNS socket (%d)", errno);
        return false;
    }
    if (zsock_setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one)) < 0) {
        NABTO_LOG_TRACE(LOG, "Cannot set SO_REUSEPORT on the mDNS socket (%d)", errno);
    }

    int status;
    if (type == NABTO_IPV6) {
        // The IPv4 socket handles IPv4.
        if (zsock_setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one)) < 0) {
            NABTO_LOG_TRACE(LOG, "Cannot set IPV6_V6ONLY on the mDNS socket (%d)", errno);
        }
        struct sockaddr_in6 addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(NM_ZEPHYR_MDNS_PORT);
        addr.sin6_addr = in6addr_any;
        status = zsock_bind(sock, (struct sockaddr*)&addr, sizeof(addr));
    } else {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(NM_ZEPHYR_MDNS_PORT);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        status = zsock_bind(sock, (struct sockaddr*)&addr, sizeof(addr));
    }
    if (status < 0) {
        NABTO_LOG_ERROR(LOG, "Cannot bind the %s mDNS socket to port %d (%d)",
                        type == NABTO_IPV6 ? "IPv6" : "IPv4", NM_ZEPHYR_MDNS_PORT, errno);
        return false;
    }
    return true;
}

struct join_context {
    int sock;
    enum np_ip_address_type type;
    size_t joined;
};

static void join_on_interface(struct net_if* iface, void* userData)
{
    struct join_context* ctx = userData;
    int ifindex = net_if_get_by_iface(iface);
    int status;
    if (ctx->type == NABTO_IPV6) {
        struct ipv6_mreq group;
        memset(&group, 0, sizeof(group));
        net_ipv6_addr_create(&group.ipv6mr_multiaddr, 0xff02, 0, 0, 0, 0, 0, 0, 0x00fb);
        group.ipv6mr_ifindex = ifindex;
        status = zsock_setsockopt(ctx->sock, IPPROTO_IPV6, IPV6_ADD_MEMBERSHIP, &group, sizeof(group));
    } else {
        struct ip_mreqn group;
        memset(&group, 0, sizeof(group));
        group.imr_multiaddr.s_addr = htonl(0xE00000FB); // 224.0.0.251
        group.imr_ifindex = ifindex;
        status = zsock_setsockopt(ctx->sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group));
    }

    // Group membership belongs to the interface, so it is already joined
    // when the network comes back up or another device instance runs.
    if (status == 0 || errno == EALREADY) {
        ctx->joined++;
    } else {
        NABTO_LOG_TRACE(LOG, "Cannot join the mDNS group on interface %d (%d)", ifindex, errno);
    }
}

/**
 * Join the mDNS multicast group on every network interface, as the unix
 * platform does. Returns the number of interfaces the group is joined on.
 */
static size_t join_mdns_group(int sock, enum np_ip_address_type type)
{
    struct join_context ctx = { .sock = sock, .type = type, .joined = 0 };
    net_if_foreach(join_on_interface, &ctx);
    return ctx.joined;
}
