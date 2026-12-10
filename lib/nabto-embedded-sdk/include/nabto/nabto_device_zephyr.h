#ifndef _NABTO_DEVICE_ZEPHYR_H_
#define _NABTO_DEVICE_ZEPHYR_H_

#include <nabto/nabto_device.h>

#include <modules/fs/nm_fs.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Get the default device, created on the first call. Safe to call from any
 * thread. Returns NULL if the device cannot be created; a later call tries
 * again.
 */
NabtoDevice* nabto_device_zephyr_get_default_instance(void);

NabtoDeviceError nabto_device_zephyr_reset_private_key(void);

NabtoDeviceError nabto_device_zephyr_load_private_key(NabtoDevice* device);

struct nm_fs nm_fs_zephyr_get_impl(void);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
