#ifndef _NABTO_INSTANCE_SLOT_ZEPHYR_H_
#define _NABTO_INSTANCE_SLOT_ZEPHYR_H_

/**
 * Thread stacks cannot be allocated from the heap without
 * CONFIG_DYNAMIC_THREAD, so each module which runs a thread defines a static
 * array of CONFIG_NABTO_DEVICE_MAX_INSTANCES stacks. A platform instance
 * acquires a slot when it is initialized and uses that index into each of
 * the arrays.
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @return a free slot in [0, CONFIG_NABTO_DEVICE_MAX_INSTANCES) or -1 if
 * every slot is in use.
 */
int nabto_instance_slot_acquire(void);

void nabto_instance_slot_release(int slot);

#ifdef __cplusplus
} //extern "C"
#endif

#endif
