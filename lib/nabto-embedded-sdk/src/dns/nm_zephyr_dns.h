#ifndef _NM_ZEPHYR_DNS_H_
#define _NM_ZEPHYR_DNS_H_

#include <platform/interfaces/np_dns.h>
#include <platform/np_types.h>

#include <nn/llist.h>

#include <zephyr/kernel.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * DNS resolver running zsock_getaddrinfo on its own thread, so a slow or
 * unreachable DNS server does not block the event queue and the core mutex.
 * It works both with Zephyr's native resolver and with offloaded sockets.
 *
 * This is a port of the SDK's nm_unix_dns resolver.
 */
struct nm_zephyr_dns_resolver {
    struct k_thread thread;
    struct k_mutex mutex;
    struct k_condvar condition;
    struct nn_llist events;
    // The request the resolver thread is resolving, if any.
    struct nm_zephyr_dns_resolve_event* current;
    // false until init has been called, the struct is zero initialized.
    bool initialized;
    bool running;
    bool stopped;
};

np_error_code nm_zephyr_dns_resolver_init(struct nm_zephyr_dns_resolver* resolver);

/**
 * Start the resolver thread on the stack belonging to the given instance
 * slot, see nabto_instance_slot_zephyr.h.
 */
np_error_code nm_zephyr_dns_resolver_run(struct nm_zephyr_dns_resolver* resolver, int slot);

/**
 * Stop the resolver. Outstanding requests are resolved with
 * NABTO_EC_STOPPED, also a request the resolver thread is busy with, its
 * result is dropped. No completion event is resolved after this call. Call
 * it from nabto_device_platform_stop_blocking before the event queue is
 * stopped.
 */
void nm_zephyr_dns_resolver_stop(struct nm_zephyr_dns_resolver* resolver);

/**
 * Stop the resolver and wait for its thread, which can take until a
 * zsock_getaddrinfo call in progress returns.
 */
void nm_zephyr_dns_resolver_deinit(struct nm_zephyr_dns_resolver* resolver);

struct np_dns nm_zephyr_dns_resolver_get_impl(struct nm_zephyr_dns_resolver* resolver);

#ifdef __cplusplus
} //extern "C"
#endif

#endif
