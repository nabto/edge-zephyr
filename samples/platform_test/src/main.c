#include <zephyr/net/net_if.h>
#include <zephyr/net/dhcpv4.h>

int main(void) {
#if defined(CONFIG_NET_DHCPV4)
    struct net_if *iface;
    iface = net_if_get_default();
    net_dhcpv4_start(iface);
#endif
    return 0;
}
