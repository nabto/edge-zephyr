#include <nabto/nabto_device.h>

#include "nabto_device_zephyr_internal.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(nabto, CONFIG_NABTO_LOG_LEVEL);

// The application, the shell and the private key functions can all ask for
// the default device or set up logging, from different threads.
K_MUTEX_DEFINE(defaultInstanceMutex);
K_MUTEX_DEFINE(loggingMutex);

static void nabto_log_output(NabtoDeviceLogMessage* msg, void* data);

void nabto_log_output(NabtoDeviceLogMessage* msg, void* data)
{
    if (msg->severity == NABTO_DEVICE_LOG_ERROR) {
        LOG_ERR("%s:%d %s", msg->file, msg->line, msg->message);
    } else if (msg->severity == NABTO_DEVICE_LOG_INFO) {
        LOG_INF("%s", msg->message);
    } else if (msg->severity == NABTO_DEVICE_LOG_WARN) {
        LOG_WRN("%s", msg->message);
    } else if (msg->severity == NABTO_DEVICE_LOG_TRACE) {
        LOG_DBG("%s:%d %s", msg->file, msg->line, msg->message);
    }
}

/**
 * The SDK log level matching CONFIG_NABTO_LOG_LEVEL. Zephyr drops messages
 * below that level anyway, so the SDK need not format them.
 */
static const char* sdk_log_level(void)
{
    switch (CONFIG_NABTO_LOG_LEVEL) {
    case LOG_LEVEL_DBG:
        return "trace";
    case LOG_LEVEL_INF:
        return "info";
    case LOG_LEVEL_WRN:
        return "warn";
    default:
        return "error";
    }
}

void nabto_device_zephyr_internal_init_logging(void)
{
    static bool loggingInitialized = false;
    k_mutex_lock(&loggingMutex, K_FOREVER);
    if (!loggingInitialized) {
        nabto_device_set_log_callback(NULL, nabto_log_output, NULL);
        nabto_device_set_log_level(NULL, sdk_log_level());
        loggingInitialized = true;
    }
    k_mutex_unlock(&loggingMutex);
}

NabtoDevice* nabto_device_zephyr_get_default_instance(void)
{
    static NabtoDevice* device = NULL;
    k_mutex_lock(&defaultInstanceMutex, K_FOREVER);
    if (device == NULL) {
        nabto_device_zephyr_internal_init_logging();
        // A failure is not remembered, so a later call tries again.
        device = nabto_device_new();
        if (device == NULL) {
            LOG_ERR("Could not create the default Nabto device");
        }
    }
    NabtoDevice* result = device;
    k_mutex_unlock(&defaultInstanceMutex);
    return result;
}
