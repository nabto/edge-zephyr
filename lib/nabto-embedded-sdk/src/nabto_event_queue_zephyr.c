#include "nabto_event_queue_zephyr.h"

#include <platform/np_allocator.h>
#include <platform/np_logging.h>
#include <platform/np_timestamp_wrapper.h>

#include <zephyr/kernel.h>

#define LOG NABTO_LOG_MODULE_PLATFORM

K_THREAD_STACK_ARRAY_DEFINE(nabtoEventQueueStacks, CONFIG_NABTO_DEVICE_MAX_INSTANCES, CONFIG_NABTO_EVENT_QUEUE_THREAD_STACK_SIZE);

struct np_event {
    struct nabto_event_queue_zephyr* queue;
    struct nm_event_queue_event event;
};

static np_error_code create_event(struct np_event_queue* obj, np_event_callback cb, void* cbData, struct np_event** event);
static void destroy_event(struct np_event* event);
static void post_event(struct np_event* event);
static bool post_event_maybe_double(struct np_event* event);
static void cancel_event(struct np_event* event);
static void post_timed_event(struct np_event* event, uint32_t milliseconds);
static void post_event_no_core_lock(struct np_event* event);

static void queue_thread(void* p1, void* p2, void* p3);
static void run_one_core_event(struct nabto_event_queue_zephyr* queue);

static struct np_event_queue_functions module = {
    .create = &create_event,
    .destroy = &destroy_event,
    .post = &post_event,
    .post_maybe_double = &post_event_maybe_double,
    .cancel = &cancel_event,
    .post_timed = &post_timed_event,
    .post_no_core_lock = &post_event_no_core_lock,
};

struct np_event_queue nabto_event_queue_zephyr_get_impl(struct nabto_event_queue_zephyr* queue)
{
    struct np_event_queue eq;
    eq.mptr = &module;
    eq.data = queue;
    return eq;
}

np_error_code nabto_event_queue_zephyr_init(struct nabto_event_queue_zephyr* queue, struct nabto_device_mutex* coreMutex, struct np_timestamp* ts)
{
    nm_event_queue_init(&queue->eventQueue);
    nm_event_queue_init(&queue->noCoreLockQueue);
    k_mutex_init(&queue->queueMutex);
    k_condvar_init(&queue->condition);
    queue->coreMutex = coreMutex;
    queue->ts = *ts;
    queue->running = false;
    queue->stopped = false;
    queue->initialized = true;
    return NABTO_EC_OK;
}

np_error_code nabto_event_queue_zephyr_run(struct nabto_event_queue_zephyr* queue, int slot)
{
    if (slot < 0 || slot >= CONFIG_NABTO_DEVICE_MAX_INSTANCES) {
        return NABTO_EC_INVALID_ARGUMENT;
    }
    k_tid_t tid = k_thread_create(&queue->thread, nabtoEventQueueStacks[slot],
                                  K_THREAD_STACK_SIZEOF(nabtoEventQueueStacks[slot]),
                                  queue_thread, queue, NULL, NULL,
                                  CONFIG_NABTO_EVENT_QUEUE_THREAD_PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(tid, "nabto_event_queue");
    queue->running = true;
    return NABTO_EC_OK;
}

void nabto_event_queue_zephyr_stop_blocking(struct nabto_event_queue_zephyr* queue)
{
    if (!queue->initialized) {
        return;
    }
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    queue->stopped = true;
    k_condvar_signal(&queue->condition);
    k_mutex_unlock(&queue->queueMutex);

    if (queue->running) {
        if (k_current_get() == &queue->thread) {
            NABTO_LOG_ERROR(LOG, "The event queue cannot be stopped from one of its own callbacks");
            return;
        }
        k_thread_join(&queue->thread, K_FOREVER);
        queue->running = false;
    }
}

void nabto_event_queue_zephyr_deinit(struct nabto_event_queue_zephyr* queue)
{
    // The thread stack is static and nm_event_queue owns no memory, the
    // events themselves are destroyed by their owners.
    nabto_event_queue_zephyr_stop_blocking(queue);
    queue->initialized = false;
}

/**
 * Take one ready event off the core queue and run it with the core mutex
 * held. The core mutex is taken before the event is taken off the queue,
 * see the comment in nabto_event_queue_zephyr.h.
 */
static void run_one_core_event(struct nabto_event_queue_zephyr* queue)
{
    struct nm_event_queue_event* event = NULL;

    nabto_device_threads_mutex_lock(queue->coreMutex);
    uint32_t now = np_timestamp_now_ms(&queue->ts);
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    (void)(nm_event_queue_take_event(&queue->eventQueue, &event) ||
           nm_event_queue_take_timed_event(&queue->eventQueue, now, &event));
    k_mutex_unlock(&queue->queueMutex);

    if (event != NULL) {
        event->cb(event->data);
    }
    nabto_device_threads_mutex_unlock(queue->coreMutex);
}

static void queue_thread(void* p1, void* p2, void* p3)
{
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);
    struct nabto_event_queue_zephyr* queue = p1;

    while (true) {
        uint32_t now = np_timestamp_now_ms(&queue->ts);
        k_mutex_lock(&queue->queueMutex, K_FOREVER);

        struct nm_event_queue_event* event = NULL;
        if (nm_event_queue_take_event(&queue->noCoreLockQueue, &event)) {
            // Copy the callback before the queue mutex is released, the
            // event can be destroyed by its owner while the callback runs.
            np_event_callback cb = event->cb;
            void* data = event->data;
            k_mutex_unlock(&queue->queueMutex);
            cb(data);
            continue;
        }

        if (nm_event_queue_has_ready_event(&queue->eventQueue, now)) {
            // The event is taken off the queue once the core mutex is held.
            // It may have been cancelled or destroyed by then.
            k_mutex_unlock(&queue->queueMutex);
            run_one_core_event(queue);
            continue;
        }

        if (queue->stopped) {
            // Ready events have been run. Timed events which are not due
            // yet are not waited for, as in the SDK's thread_event_queue.
            k_mutex_unlock(&queue->queueMutex);
            return;
        }

        uint32_t nextEvent = 0;
        if (nm_event_queue_next_timed_event(&queue->eventQueue, &nextEvent)) {
            int32_t diff = np_timestamp_difference(nextEvent, now);
            if (diff < 0) {
                diff = 0;
            }
            k_condvar_wait(&queue->condition, &queue->queueMutex, K_MSEC(diff));
        } else {
            k_condvar_wait(&queue->condition, &queue->queueMutex, K_FOREVER);
        }
        k_mutex_unlock(&queue->queueMutex);
    }
}

static np_error_code create_event(struct np_event_queue* obj, np_event_callback cb, void* cbData, struct np_event** event)
{
    struct np_event* ev = np_calloc(1, sizeof(struct np_event));
    if (ev == NULL) {
        return NABTO_EC_OUT_OF_MEMORY;
    }
    nm_event_queue_event_init(&ev->event, cb, cbData);
    ev->queue = obj->data;
    *event = ev;
    return NABTO_EC_OK;
}

static void destroy_event(struct np_event* event)
{
    struct nabto_event_queue_zephyr* queue = event->queue;
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    nm_event_queue_event_deinit(&event->event);
    k_mutex_unlock(&queue->queueMutex);
    np_free(event);
}

static void post_event(struct np_event* event)
{
    struct nabto_event_queue_zephyr* queue = event->queue;
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    nm_event_queue_post_event(&queue->eventQueue, &event->event);
    k_condvar_signal(&queue->condition);
    k_mutex_unlock(&queue->queueMutex);
}

static bool post_event_maybe_double(struct np_event* event)
{
    struct nabto_event_queue_zephyr* queue = event->queue;
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    bool status = nm_event_queue_post_event_maybe_double(&queue->eventQueue, &event->event);
    k_condvar_signal(&queue->condition);
    k_mutex_unlock(&queue->queueMutex);
    return status;
}

static void post_event_no_core_lock(struct np_event* event)
{
    struct nabto_event_queue_zephyr* queue = event->queue;
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    nm_event_queue_post_event(&queue->noCoreLockQueue, &event->event);
    k_condvar_signal(&queue->condition);
    k_mutex_unlock(&queue->queueMutex);
}

static void cancel_event(struct np_event* event)
{
    struct nabto_event_queue_zephyr* queue = event->queue;
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    nm_event_queue_cancel_event(&event->event);
    k_mutex_unlock(&queue->queueMutex);
}

static void post_timed_event(struct np_event* event, uint32_t milliseconds)
{
    struct nabto_event_queue_zephyr* queue = event->queue;
    uint32_t timestamp = np_timestamp_now_ms(&queue->ts) + milliseconds;
    k_mutex_lock(&queue->queueMutex, K_FOREVER);
    nm_event_queue_post_timed_event(&queue->eventQueue, &event->event, timestamp);
    k_condvar_signal(&queue->condition);
    k_mutex_unlock(&queue->queueMutex);
}
