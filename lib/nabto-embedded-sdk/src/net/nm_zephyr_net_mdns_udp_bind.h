#ifndef _NM_ZEPHYR_NET_MDNS_UDP_BIND_H_
#define _NM_ZEPHYR_NET_MDNS_UDP_BIND_H_

#include "nm_zephyr_net.h"

#include <modules/mdns/nm_mdns_udp_bind.h>

struct nm_mdns_udp_bind nm_zephyr_net_mdns_udp_bind_get_impl(struct nm_zephyr_net* ctx);

/**
 * Bind an mDNS socket again when the network comes back up. Called with the
 * net mutex held.
 */
np_error_code nm_zephyr_net_mdns_rebind(struct np_udp_socket* sock);

#endif
