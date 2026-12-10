#include <nabto/nabto_device_zephyr.h>

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>

#include <platform/np_allocator.h>

#include <errno.h>
#include <string.h>

#define PRIVATE_KEY_SETTING "nabto/private_key"

LOG_MODULE_DECLARE(nabto);

// Protects the cached key, which the settings handler can replace at any time.
K_MUTEX_DEFINE(privateKeyMutex);

// The private key stored in settings, once it has been loaded or saved.
static char* cachedPrivateKey = NULL;

// True if a stored private key could not be read. A new key must not be
// generated then, as it would replace the device's identity.
static bool storedKeyUnreadable = false;

static int private_key_set(const char *name, size_t len_rd,
                           settings_read_cb read_cb, void *cb_arg)
{
    char* key = np_calloc(1, len_rd + 1);
    ssize_t len = -ENOMEM;
    if (key != NULL) {
        len = read_cb(cb_arg, key, len_rd);
    }

    bool read = key != NULL && len == (ssize_t)len_rd;
    k_mutex_lock(&privateKeyMutex, K_FOREVER);
    if (read) {
        np_free(cachedPrivateKey);
        cachedPrivateKey = key;
        storedKeyUnreadable = false;
    } else {
        LOG_ERR("Failed to read " PRIVATE_KEY_SETTING " (err %zd)", len);
        storedKeyUnreadable = true;
    }
    k_mutex_unlock(&privateKeyMutex);

    if (!read) {
        np_free(key);
        return len < 0 ? len : -EIO;
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(nabto_private_key, PRIVATE_KEY_SETTING, NULL, private_key_set, NULL, NULL);

NabtoDeviceError nabto_device_zephyr_reset_private_key(void)
{
    NabtoDevice* device = nabto_device_zephyr_get_default_instance();
    if (device == NULL) {
        return NABTO_DEVICE_EC_UNKNOWN;
    }
    char* privateKey = NULL;
    NabtoDeviceError ec = nabto_device_create_private_key(device, &privateKey);
    if (ec != NABTO_DEVICE_EC_OK) {
        return ec;
    }

    size_t privateKeyLength = strlen(privateKey);
    char* key = np_calloc(1, privateKeyLength + 1);
    if (key == NULL) {
        ec = NABTO_DEVICE_EC_OUT_OF_MEMORY;
    } else {
        memcpy(key, privateKey, privateKeyLength);
        // The cached key is only replaced once the new key is stored, so a
        // failed save leaves the device with its current identity.
        int error = settings_save_one(PRIVATE_KEY_SETTING, key, privateKeyLength);
        if (error != 0) {
            LOG_ERR("Failed to save " PRIVATE_KEY_SETTING " (err %d)", error);
            np_free(key);
            ec = NABTO_DEVICE_EC_FAILED;
        } else {
            k_mutex_lock(&privateKeyMutex, K_FOREVER);
            np_free(cachedPrivateKey);
            cachedPrivateKey = key;
            storedKeyUnreadable = false;
            k_mutex_unlock(&privateKeyMutex);
        }
    }
    nabto_device_string_free(privateKey);
    return ec;
}

NabtoDeviceError nabto_device_zephyr_load_private_key(NabtoDevice* device)
{
    k_mutex_lock(&privateKeyMutex, K_FOREVER);
    bool cached = cachedPrivateKey != NULL;
    k_mutex_unlock(&privateKeyMutex);

    if (!cached) {
        // Read the stored key, in case settings_load has not been called yet.
        int error = settings_load_subtree(PRIVATE_KEY_SETTING);
        if (error != 0) {
            LOG_ERR("Failed to load " PRIVATE_KEY_SETTING " (err %d)", error);
            return NABTO_DEVICE_EC_FAILED;
        }
        k_mutex_lock(&privateKeyMutex, K_FOREVER);
        bool create = cachedPrivateKey == NULL && !storedKeyUnreadable;
        k_mutex_unlock(&privateKeyMutex);
        if (create) {
            NabtoDeviceError ec = nabto_device_zephyr_reset_private_key();
            if (ec != NABTO_DEVICE_EC_OK) {
                return ec;
            }
        }
    }

    NabtoDeviceError ec;
    k_mutex_lock(&privateKeyMutex, K_FOREVER);
    if (cachedPrivateKey != NULL) {
        ec = nabto_device_set_private_key(device, cachedPrivateKey);
    } else {
        LOG_ERR("The stored private key cannot be read, not replacing it with a new key");
        ec = NABTO_DEVICE_EC_FAILED;
    }
    k_mutex_unlock(&privateKeyMutex);
    return ec;
}
