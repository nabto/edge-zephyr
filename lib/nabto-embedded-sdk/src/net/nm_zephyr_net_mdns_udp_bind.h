#ifndef _NM_ZEPHYR_NET_MDNS_UDP_BIND_H_
#define _NM_ZEPHYR_NET_MDNS_UDP_BIND_H_

#include "nm_zephyr_net.h"

#include <modules/mdns/nm_mdns_udp_bind.h>

struct nm_libevent_context;

struct nm_mdns_udp_bind nm_zephyr_net_mdns_udp_bind_get_impl(struct nm_zephyr_net* ctx);

// Bind functions also used to rebind mdns sockets when the network comes back up.
np_error_code nm_zephyr_net_async_bind_mdns_ipv4_ec(struct np_udp_socket* sock);
np_error_code nm_zephyr_net_async_bind_mdns_ipv6_ec(struct np_udp_socket* sock);

#endif
