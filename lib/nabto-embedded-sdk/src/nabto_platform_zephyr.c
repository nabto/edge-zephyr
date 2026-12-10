#include <api/nabto_device_platform.h>

#include <platform/np_error_code.h>
#include <platform/np_allocator.h>
#include <platform/np_completion_event.h>
#include <platform/np_logging.h>

#include <api/nabto_device_defines.h>
#include <api/nabto_device_integration.h>

#include <net/nm_zephyr_net.h>
#include <net/nm_zephyr_net_mdns_udp_bind.h>

#include "nabto_event_queue_zephyr.h"
#include "nabto_instance_slot_zephyr.h"
#include <ts/nm_zephyr_timestamp.h>
#include <dns/nm_zephyr_dns.h>

#include <modules/mdns/nm_mdns_server.h>



#define LOG NABTO_LOG_MODULE_PLATFORM


struct nabto_device_platform_zephyr {
    // Index into the static thread stacks of the modules, -1 if none.
    int slot;
    bool stopped;
    struct nm_zephyr_net netCtx;
    struct nabto_event_queue_zephyr eventQueueZephyr;
    struct nm_zephyr_dns_resolver dnsResolver;
#if defined(CONFIG_NABTO_MDNS)
    bool mdnsInitialized;
    struct nm_mdns_server mdnsServer;
#endif
};

/**
 * On failure the SDK calls nabto_device_platform_stop_blocking and
 * nabto_device_platform_deinit, which clean up what has been initialized.
 */
np_error_code nabto_device_platform_init(struct nabto_device_context* device, struct nabto_device_mutex* coreMutex)
{
    struct nabto_device_platform_zephyr* platformAdapter = np_calloc(1, sizeof(struct nabto_device_platform_zephyr));
    if (platformAdapter == NULL) {
        return NABTO_EC_OUT_OF_MEMORY;
    }
    platformAdapter->slot = -1;
    nabto_device_integration_set_platform_data(device, platformAdapter);

    platformAdapter->slot = nabto_instance_slot_acquire();
    if (platformAdapter->slot < 0) {
        NABTO_LOG_ERROR(LOG, "Cannot create more than CONFIG_NABTO_DEVICE_MAX_INSTANCES (%d) device instances", CONFIG_NABTO_DEVICE_MAX_INSTANCES);
        return NABTO_EC_OUT_OF_MEMORY;
    }

    struct np_timestamp timestamp = nm_zephyr_ts_get_impl();

    np_error_code ec = nabto_event_queue_zephyr_init(&platformAdapter->eventQueueZephyr, coreMutex, &timestamp);
    if (ec != NABTO_EC_OK) {
        return ec;
    }

    ec = nm_zephyr_net_init(&platformAdapter->netCtx);
    if (ec != NABTO_EC_OK) {
        return ec;
    }

    ec = nm_zephyr_dns_resolver_init(&platformAdapter->dnsResolver);
    if (ec != NABTO_EC_OK) {
        return ec;
    }

    struct np_udp udp = nm_zephyr_net_udp_get_impl(&platformAdapter->netCtx);
    struct np_tcp tcp = nm_zephyr_net_tcp_get_impl(&platformAdapter->netCtx);
    struct np_event_queue eq = nabto_event_queue_zephyr_get_impl(&platformAdapter->eventQueueZephyr);
    struct np_dns dns = nm_zephyr_dns_resolver_get_impl(&platformAdapter->dnsResolver);

    struct np_local_ip localIp = nm_zephyr_net_local_ip_get_impl(&platformAdapter->netCtx);

#if defined(CONFIG_NABTO_MDNS)
    struct nm_mdns_udp_bind mdnsUdpBind = nm_zephyr_net_mdns_udp_bind_get_impl(&platformAdapter->netCtx);
    ec = nm_mdns_server_init(&platformAdapter->mdnsServer, &eq, &udp, &mdnsUdpBind, &localIp);
    if (ec != NABTO_EC_OK) {
        NABTO_LOG_ERROR(LOG, "Could not start mdns server");
        return ec;
    }
    platformAdapter->mdnsInitialized = true;
    struct np_mdns mdnsImpl = nm_mdns_server_get_impl(&platformAdapter->mdnsServer);
#endif

    ec = nabto_event_queue_zephyr_run(&platformAdapter->eventQueueZephyr, platformAdapter->slot);
    if (ec != NABTO_EC_OK) {
        return ec;
    }

    ec = nm_zephyr_net_run(&platformAdapter->netCtx, platformAdapter->slot);
    if (ec != NABTO_EC_OK) {
        return ec;
    }

    ec = nm_zephyr_dns_resolver_run(&platformAdapter->dnsResolver, platformAdapter->slot);
    if (ec != NABTO_EC_OK) {
        return ec;
    }

    nabto_device_integration_set_udp_impl(device, &udp);
    nabto_device_integration_set_tcp_impl(device, &tcp);
    nabto_device_integration_set_timestamp_impl(device, &timestamp);
    nabto_device_integration_set_dns_impl(device, &dns);
    nabto_device_integration_set_event_queue_impl(device, &eq);
    nabto_device_integration_set_local_ip_impl(device, &localIp);
#if defined(CONFIG_NABTO_MDNS)
    nabto_device_integration_set_mdns_impl(device, &mdnsImpl);
#endif

    return NABTO_EC_OK;
}

/**
 * Called from nabto_device_free after nabto_device_platform_stop_blocking.
 */
void nabto_device_platform_deinit(struct nabto_device_context* device)
{
    struct nabto_device_platform_zephyr* platformAdapter = nabto_device_integration_get_platform_data(device);
    if (platformAdapter == NULL) {
        return;
    }
    // Stops anything still running if stop_blocking was not called.
    nabto_device_platform_stop_blocking(device);

#if defined(CONFIG_NABTO_MDNS)
    if (platformAdapter->mdnsInitialized) {
        nm_mdns_server_deinit(&platformAdapter->mdnsServer);
    }
#endif
    nm_zephyr_dns_resolver_deinit(&platformAdapter->dnsResolver);
    nm_zephyr_net_deinit(&platformAdapter->netCtx);
    nabto_event_queue_zephyr_deinit(&platformAdapter->eventQueueZephyr);
    nabto_instance_slot_release(platformAdapter->slot);
    nabto_device_integration_set_platform_data(device, NULL);
    np_free(platformAdapter);
}

/**
 * The SDK arms closeEvent before this is called, it must be resolved exactly
 * once.
 */
void nabto_device_platform_close(struct nabto_device_context* device, struct np_completion_event* closeEvent)
{
#if defined(CONFIG_NABTO_MDNS)
    struct nabto_device_platform_zephyr* platformAdapter = nabto_device_integration_get_platform_data(device);
    if (platformAdapter != NULL && platformAdapter->mdnsInitialized) {
        nm_mdns_server_close(&platformAdapter->mdnsServer, closeEvent);
        return;
    }
#else
    (void)device;
#endif
    np_completion_event_resolve(closeEvent, NABTO_EC_OK);
}

/**
 * Called from nabto_device_stop, nabto_device_free, and when
 * nabto_device_new fails. It may be called more than once, and before
 * nabto_device_platform_init has finished. It must not be called from an
 * event queue callback.
 */
void nabto_device_platform_stop_blocking(struct nabto_device_context* device)
{
    struct nabto_device_platform_zephyr* platformAdapter = nabto_device_integration_get_platform_data(device);
    if (platformAdapter == NULL || platformAdapter->stopped) {
        return;
    }
    platformAdapter->stopped = true;

#if defined(CONFIG_NABTO_MDNS)
    if (platformAdapter->mdnsInitialized) {
        nm_mdns_server_stop(&platformAdapter->mdnsServer);
    }
#endif
    // Stop the network and DNS first so no completion event is resolved
    // after the event queue has run its last events.
    nm_zephyr_net_stop_blocking(&platformAdapter->netCtx);
    // Outstanding DNS requests are resolved with NABTO_EC_STOPPED, the event
    // queue runs those callbacks before it stops. A lookup in progress is
    // not waited for here, deinit joins the resolver thread.
    nm_zephyr_dns_resolver_stop(&platformAdapter->dnsResolver);
    nabto_event_queue_zephyr_stop_blocking(&platformAdapter->eventQueueZephyr);
}
