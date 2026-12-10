#include "nm_zephyr_dns.h"

#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/dns_resolve.h>

#include <platform/np_allocator.h>
#include <platform/np_completion_event.h>
#include <platform/np_error_code.h>
#include <platform/np_ip_address.h>
#include <platform/np_logging.h>

#include <nn/string.h>

#include <errno.h>
#include <string.h>

#define LOG NABTO_LOG_MODULE_DNS

K_THREAD_STACK_ARRAY_DEFINE(nmZephyrDnsStacks, CONFIG_NABTO_DEVICE_MAX_INSTANCES, CONFIG_NABTO_DNS_THREAD_STACK_SIZE);

struct nm_zephyr_dns_resolve_event {
    struct nn_llist_node eventsNode;
    struct np_ip_address* ips;
    size_t ipsSize;
    size_t* ipsResolved;
    // The resolver's own copy, the caller's host can be freed once the
    // request is resolved.
    char* host;
    int family;
    // NULL if the request has been resolved with NABTO_EC_STOPPED.
    struct np_completion_event* completionEvent;
};

static void async_resolve_v4(struct np_dns* obj, const char* host, struct np_ip_address* ips, size_t ipsSize, size_t* ipsResolved, struct np_completion_event* completionEvent);
static void async_resolve_v6(struct np_dns* obj, const char* host, struct np_ip_address* ips, size_t ipsSize, size_t* ipsResolved, struct np_completion_event* completionEvent);
static void async_resolve(struct nm_zephyr_dns_resolver* resolver, int family, const char* host, struct np_ip_address* ips, size_t ipsSize, size_t* ipsResolved, struct np_completion_event* completionEvent);
static void resolve_thread(void* p1, void* p2, void* p3);
static void free_event(struct nm_zephyr_dns_resolve_event* event);

static struct np_dns_functions module = {
    .async_resolve_v4 = &async_resolve_v4,
    .async_resolve_v6 = &async_resolve_v6
};

struct np_dns nm_zephyr_dns_resolver_get_impl(struct nm_zephyr_dns_resolver* resolver)
{
    struct np_dns dns;
    dns.mptr = &module;
    dns.data = resolver;
    return dns;
}

np_error_code nm_zephyr_dns_resolver_init(struct nm_zephyr_dns_resolver* resolver)
{
    nn_llist_init(&resolver->events);
    k_mutex_init(&resolver->mutex);
    k_condvar_init(&resolver->condition);
    resolver->current = NULL;
    resolver->running = false;
    resolver->stopped = false;
    resolver->initialized = true;
    return NABTO_EC_OK;
}

np_error_code nm_zephyr_dns_resolver_run(struct nm_zephyr_dns_resolver* resolver, int slot)
{
    if (slot < 0 || slot >= CONFIG_NABTO_DEVICE_MAX_INSTANCES) {
        return NABTO_EC_INVALID_ARGUMENT;
    }
    k_tid_t tid = k_thread_create(&resolver->thread, nmZephyrDnsStacks[slot],
                                  K_THREAD_STACK_SIZEOF(nmZephyrDnsStacks[slot]),
                                  resolve_thread, resolver, NULL, NULL,
                                  CONFIG_NABTO_DNS_THREAD_PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(tid, "nabto_dns");
    resolver->running = true;
    return NABTO_EC_OK;
}

void nm_zephyr_dns_resolver_stop(struct nm_zephyr_dns_resolver* resolver)
{
    if (!resolver->initialized) {
        return;
    }
    k_mutex_lock(&resolver->mutex, K_FOREVER);
    if (resolver->stopped) {
        k_mutex_unlock(&resolver->mutex);
        return;
    }
    resolver->stopped = true;

    while (!nn_llist_empty(&resolver->events)) {
        struct nn_llist_iterator first = nn_llist_begin(&resolver->events);
        struct nm_zephyr_dns_resolve_event* event = nn_llist_get_item(&first);
        nn_llist_erase(&first);
        np_completion_event_resolve(event->completionEvent, NABTO_EC_STOPPED);
        free_event(event);
    }
    if (resolver->current != NULL && resolver->current->completionEvent != NULL) {
        // zsock_getaddrinfo cannot be cancelled, the resolver thread drops
        // the result.
        np_completion_event_resolve(resolver->current->completionEvent, NABTO_EC_STOPPED);
        resolver->current->completionEvent = NULL;
    }
    k_condvar_signal(&resolver->condition);
    k_mutex_unlock(&resolver->mutex);
}

void nm_zephyr_dns_resolver_deinit(struct nm_zephyr_dns_resolver* resolver)
{
    if (!resolver->initialized) {
        return;
    }
    nm_zephyr_dns_resolver_stop(resolver);
    if (resolver->running) {
        // Waits for a zsock_getaddrinfo call in progress, its result is
        // dropped.
        k_thread_join(&resolver->thread, K_FOREVER);
        resolver->running = false;
    }
    resolver->initialized = false;
}

/**
 * Resolve into ips, which is owned by the resolver thread. The caller's ips
 * array is only written if the request is still outstanding.
 */
static np_error_code resolve_one_ec(struct nm_zephyr_dns_resolve_event* event, struct np_ip_address* ips, size_t* ipsResolved)
{
    *ipsResolved = 0;
    struct zsock_addrinfo hints;
    struct zsock_addrinfo* infoptr = NULL;
    memset(&hints, 0, sizeof(hints));

    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_family = event->family;

    NABTO_LOG_TRACE(LOG, "Resolving host: %s", event->host);

    int res = zsock_getaddrinfo(event->host, NULL, &hints, &infoptr);
    if (res != 0) {
        // Errors may be protocol specific, and not significant. If everything fails, the user will get an error
        if (res == DNS_EAI_SYSTEM) {
            NABTO_LOG_TRACE(LOG, "Failed to get address info for family %d: (%i) '%s'", event->family, errno, strerror(errno));
        } else {
            NABTO_LOG_TRACE(LOG, "Failed to get address info for family %d: (%i) '%s'", event->family, res, zsock_gai_strerror(res));
        }
        return NABTO_EC_NOT_FOUND;
    }

    size_t resolved = 0;
    for (struct zsock_addrinfo* p = infoptr; p != NULL; p = p->ai_next) {
        if (resolved >= event->ipsSize) {
            break;
        }
        if (p->ai_family == AF_INET) {
            ips[resolved].type = NABTO_IPV4;
            struct sockaddr_in* addr = (struct sockaddr_in*)p->ai_addr;
            memcpy(ips[resolved].ip.v4, &addr->sin_addr, sizeof(addr->sin_addr));
            resolved++;
        } else if (p->ai_family == AF_INET6) {
            ips[resolved].type = NABTO_IPV6;
            struct sockaddr_in6* addr = (struct sockaddr_in6*)p->ai_addr;
            memcpy(ips[resolved].ip.v6, &addr->sin6_addr, sizeof(addr->sin6_addr));
            resolved++;
        }
    }

    *ipsResolved = resolved;
    zsock_freeaddrinfo(infoptr);
    return NABTO_EC_OK;
}

static void resolve_one(struct nm_zephyr_dns_resolver* resolver, struct nm_zephyr_dns_resolve_event* event)
{
    size_t resolved = 0;
    np_error_code ec = NABTO_EC_OUT_OF_MEMORY;
    struct np_ip_address* ips = NULL;
    if (event->ipsSize > 0) {
        ips = np_calloc(event->ipsSize, sizeof(struct np_ip_address));
    }
    if (ips != NULL || event->ipsSize == 0) {
        ec = resolve_one_ec(event, ips, &resolved);
    }

    k_mutex_lock(&resolver->mutex, K_FOREVER);
    resolver->current = NULL;
    if (event->completionEvent != NULL) {
        if (ec == NABTO_EC_OK && ips != NULL && resolved > 0) {
            memcpy(event->ips, ips, resolved * sizeof(struct np_ip_address));
        }
        *event->ipsResolved = resolved;
        np_completion_event_resolve(event->completionEvent, ec);
    }
    k_mutex_unlock(&resolver->mutex);
    np_free(ips);
    free_event(event);
}

static void resolve_thread(void* p1, void* p2, void* p3)
{
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);
    struct nm_zephyr_dns_resolver* resolver = p1;
    while (true) {
        k_mutex_lock(&resolver->mutex, K_FOREVER);
        if (resolver->stopped) {
            k_mutex_unlock(&resolver->mutex);
            return;
        }
        if (nn_llist_empty(&resolver->events)) {
            k_condvar_wait(&resolver->condition, &resolver->mutex, K_FOREVER);
            k_mutex_unlock(&resolver->mutex);
        } else {
            struct nn_llist_iterator first = nn_llist_begin(&resolver->events);
            struct nm_zephyr_dns_resolve_event* event = nn_llist_get_item(&first);
            nn_llist_erase(&first);
            resolver->current = event;
            k_mutex_unlock(&resolver->mutex);
            resolve_one(resolver, event);
        }
    }
}

static void free_event(struct nm_zephyr_dns_resolve_event* event)
{
    np_free(event->host);
    np_free(event);
}

static void async_resolve_v4(struct np_dns* obj, const char* host, struct np_ip_address* ips, size_t ipsSize, size_t* ipsResolved, struct np_completion_event* completionEvent)
{
    async_resolve(obj->data, AF_INET, host, ips, ipsSize, ipsResolved, completionEvent);
}

static void async_resolve_v6(struct np_dns* obj, const char* host, struct np_ip_address* ips, size_t ipsSize, size_t* ipsResolved, struct np_completion_event* completionEvent)
{
    async_resolve(obj->data, AF_INET6, host, ips, ipsSize, ipsResolved, completionEvent);
}

static void async_resolve(struct nm_zephyr_dns_resolver* resolver, int family, const char* host, struct np_ip_address* ips, size_t ipsSize, size_t* ipsResolved, struct np_completion_event* completionEvent)
{
    *ipsResolved = 0;
    struct nm_zephyr_dns_resolve_event* r = np_calloc(1, sizeof(struct nm_zephyr_dns_resolve_event));
    if (r == NULL) {
        np_completion_event_resolve(completionEvent, NABTO_EC_OUT_OF_MEMORY);
        return;
    }
    r->host = nn_strdup(host, np_allocator_get());
    if (r->host == NULL) {
        np_free(r);
        np_completion_event_resolve(completionEvent, NABTO_EC_OUT_OF_MEMORY);
        return;
    }
    r->ips = ips;
    r->ipsSize = ipsSize;
    r->ipsResolved = ipsResolved;
    r->completionEvent = completionEvent;
    r->family = family;

    // The stopped check and the append are done under one lock, so a
    // request is either queued before stop, which then resolves it, or
    // resolved here.
    k_mutex_lock(&resolver->mutex, K_FOREVER);
    if (resolver->stopped) {
        k_mutex_unlock(&resolver->mutex);
        free_event(r);
        np_completion_event_resolve(completionEvent, NABTO_EC_STOPPED);
        return;
    }
    nn_llist_append(&resolver->events, &r->eventsNode, r);
    k_condvar_signal(&resolver->condition);
    k_mutex_unlock(&resolver->mutex);
}
