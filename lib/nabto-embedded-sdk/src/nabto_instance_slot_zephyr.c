#include "nabto_instance_slot_zephyr.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

BUILD_ASSERT(CONFIG_NABTO_DEVICE_MAX_INSTANCES <= ATOMIC_BITS, "Too many Nabto device instances");

static atomic_t usedSlots = ATOMIC_INIT(0);

int nabto_instance_slot_acquire(void)
{
    for (int i = 0; i < CONFIG_NABTO_DEVICE_MAX_INSTANCES; i++) {
        if (!atomic_test_and_set_bit(&usedSlots, i)) {
            return i;
        }
    }
    return -1;
}

void nabto_instance_slot_release(int slot)
{
    if (slot >= 0 && slot < CONFIG_NABTO_DEVICE_MAX_INSTANCES) {
        atomic_clear_bit(&usedSlots, slot);
    }
}
