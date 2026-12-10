#ifndef _NABTO_EVENT_QUEUE_ZEPHYR_H_
#define _NABTO_EVENT_QUEUE_ZEPHYR_H_

#include <api/nabto_device_threads.h>
#include <modules/event_queue/nm_event_queue.h>
#include <platform/interfaces/np_event_queue.h>
#include <platform/interfaces/np_timestamp.h>

#include <zephyr/kernel.h>

/**
 * Event queue running on its own Zephyr thread.
 *
 * It follows the SDK's thread_event_queue: an event is only taken off the
 * queue while the core mutex is held, and the core only destroys or cancels
 * events while holding the core mutex. So once an event has been taken off
 * the queue it cannot be destroyed before its callback has run, and an event
 * which is destroyed while it waits in the queue is simply removed from it.
 * Nothing touches an event after its callback has returned, so a callback
 * may destroy its own event.
 *
 * Events posted with post_no_core_lock (future callbacks to the application,
 * used because the library is built with NABTO_DEVICE_NO_FUTURE_QUEUE) are
 * kept in a separate queue and run without the core mutex.
 */

#ifdef __cplusplus
extern "C" {
#endif

struct nabto_event_queue_zephyr {
    // coreMutex synchronizes all access to the core of the device. It is
    // taken before an event is taken off the queue and held while the
    // callback runs.
    struct nabto_device_mutex* coreMutex;

    // queueMutex protects the queues and the stopped flag. Lock order is
    // coreMutex before queueMutex.
    struct k_mutex queueMutex;
    struct k_condvar condition;
    struct nm_event_queue eventQueue;
    struct nm_event_queue noCoreLockQueue;
    struct np_timestamp ts;

    struct k_thread thread;
    // false until init has been called, the struct is zero initialized.
    bool initialized;
    bool running;
    bool stopped;
};

np_error_code nabto_event_queue_zephyr_init(struct nabto_event_queue_zephyr* queue, struct nabto_device_mutex* coreMutex, struct np_timestamp* ts);

/**
 * Start the queue thread on the stack belonging to the given instance slot,
 * see nabto_instance_slot_zephyr.h.
 */
np_error_code nabto_event_queue_zephyr_run(struct nabto_event_queue_zephyr* queue, int slot);

/**
 * Stop the queue thread and wait for it to exit. Events which are ready
 * when stop is called are run first, timed events which are not yet due are
 * not run. Must not be called from the queue thread.
 */
void nabto_event_queue_zephyr_stop_blocking(struct nabto_event_queue_zephyr* queue);

/**
 * Free the resources of a queue which has been stopped, or never started.
 */
void nabto_event_queue_zephyr_deinit(struct nabto_event_queue_zephyr* queue);

struct np_event_queue nabto_event_queue_zephyr_get_impl(struct nabto_event_queue_zephyr* queue);

#ifdef __cplusplus
} //extern "C"
#endif

#endif
