#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/util.h>

#include <nabto/nabto_device.h>
#include <nabto/nabto_device_experimental.h>
#include <nabto/nabto_device_zephyr.h>

#include <string.h>

LOG_MODULE_REGISTER(main);

// A client opens a stream on this port and gets back everything it writes.
#define ECHO_STREAM_PORT 42
#define READ_BUFFER_SIZE 1024

#define ASSERT_NABTO_EC(ec) __ASSERT(ec == NABTO_DEVICE_EC_OK, "Call failed %s", nabto_device_error_get_message(ec))

// One echo stream. The SDK calls the future callbacks below on its own
// thread; each stream runs as a chain of them: accept, then read and write
// until the client closes its side, then close.
struct echo_stream {
    NabtoDevice* device;
    NabtoDeviceStream* stream;
    uint8_t buffer[READ_BUFFER_SIZE];
    size_t length;
};

static void start_read(struct echo_stream* s);
static void start_close(struct echo_stream* s);

static void echo_stream_free(struct echo_stream* s)
{
    nabto_device_stream_free(s->stream);
    k_free(s);
}

static void closed(NabtoDeviceFuture* future, NabtoDeviceError ec, void* userData)
{
    ARG_UNUSED(ec);
    struct echo_stream* s = userData;
    nabto_device_future_free(future);
    LOG_INF("Stream closed");
    echo_stream_free(s);
}

static void wrote(NabtoDeviceFuture* future, NabtoDeviceError ec, void* userData)
{
    struct echo_stream* s = userData;
    nabto_device_future_free(future);
    if (ec != NABTO_DEVICE_EC_OK) {
        LOG_INF("Stream write failed: %s", nabto_device_error_get_message(ec));
        echo_stream_free(s);
        return;
    }
    start_read(s);
}

static void has_read(NabtoDeviceFuture* future, NabtoDeviceError ec, void* userData)
{
    struct echo_stream* s = userData;
    nabto_device_future_free(future);
    if (ec == NABTO_DEVICE_EC_EOF) {
        // The client has closed its side: close ours too.
        start_close(s);
        return;
    }
    if (ec != NABTO_DEVICE_EC_OK) {
        LOG_INF("Stream read failed: %s", nabto_device_error_get_message(ec));
        echo_stream_free(s);
        return;
    }
    NabtoDeviceFuture* writeFuture = nabto_device_future_new(s->device);
    if (writeFuture == NULL) {
        echo_stream_free(s);
        return;
    }
    nabto_device_stream_write(s->stream, writeFuture, s->buffer, s->length);
    nabto_device_future_set_callback(writeFuture, wrote, s);
}

static void start_read(struct echo_stream* s)
{
    NabtoDeviceFuture* readFuture = nabto_device_future_new(s->device);
    if (readFuture == NULL) {
        echo_stream_free(s);
        return;
    }
    nabto_device_stream_read_some(s->stream, readFuture, s->buffer, sizeof(s->buffer), &s->length);
    nabto_device_future_set_callback(readFuture, has_read, s);
}

static void start_close(struct echo_stream* s)
{
    NabtoDeviceFuture* closeFuture = nabto_device_future_new(s->device);
    if (closeFuture == NULL) {
        echo_stream_free(s);
        return;
    }
    nabto_device_stream_close(s->stream, closeFuture);
    nabto_device_future_set_callback(closeFuture, closed, s);
}

static void accepted(NabtoDeviceFuture* future, NabtoDeviceError ec, void* userData)
{
    struct echo_stream* s = userData;
    nabto_device_future_free(future);
    if (ec != NABTO_DEVICE_EC_OK) {
        LOG_INF("Could not accept stream: %s", nabto_device_error_get_message(ec));
        echo_stream_free(s);
        return;
    }
    LOG_INF("Stream opened");
    start_read(s);
}

int main(void)
{
    int status;
    status = settings_subsys_init();
    if (status != 0) {
        LOG_ERR("Cannot init settings %s", strerror(-status));
        return 1;
    }
    status = settings_load();
    __ASSERT(status == 0, "cannot load settings");

#if CONFIG_NET_DHCPV4
    net_dhcpv4_start(net_if_get_default());
#endif

    NabtoDeviceError ec;

    NabtoDevice* device = nabto_device_zephyr_get_default_instance();

    __ASSERT(device != NULL, "Device is NULL");

    // The key from CONFIG_SIMPLE_STREAM_PRIVATE_KEY if it is set, otherwise this device's own
    // key, created on the first boot and kept in settings.
    if (strlen(CONFIG_SIMPLE_STREAM_PRIVATE_KEY) > 0) {
        uint8_t key[32];
        if (strlen(CONFIG_SIMPLE_STREAM_PRIVATE_KEY) != 2 * sizeof(key) ||
            hex2bin(CONFIG_SIMPLE_STREAM_PRIVATE_KEY, strlen(CONFIG_SIMPLE_STREAM_PRIVATE_KEY), key, sizeof(key)) != sizeof(key)) {
            LOG_ERR("CONFIG_SIMPLE_STREAM_PRIVATE_KEY must be 64 hex characters");
            return 1;
        }
        ec = nabto_device_set_private_key_secp256r1(device, key, sizeof(key));
        if (ec != NABTO_DEVICE_EC_OK) {
            LOG_ERR("Could not set the private key: %s", nabto_device_error_get_message(ec));
            return 1;
        }
    } else {
        ec = nabto_device_zephyr_load_private_key(device);
        if (ec != NABTO_DEVICE_EC_OK) {
            LOG_ERR("Could not load or create the private key: %s", nabto_device_error_get_message(ec));
            return 1;
        }
    }

    char* fp = NULL;
    ec = nabto_device_get_device_fingerprint(device, &fp);
    ASSERT_NABTO_EC(ec);
    LOG_INF("Device fingerprint: %s", fp);
    nabto_device_string_free(fp);

    if (strlen(CONFIG_SIMPLE_STREAM_PRODUCT_ID) == 0 || strlen(CONFIG_SIMPLE_STREAM_DEVICE_ID) == 0) {
        LOG_ERR("Set CONFIG_SIMPLE_STREAM_PRODUCT_ID and CONFIG_SIMPLE_STREAM_DEVICE_ID to a device created in the Nabto Cloud Console with the fingerprint above, see the README");
        return 1;
    }
    ec = nabto_device_set_product_id(device, CONFIG_SIMPLE_STREAM_PRODUCT_ID);
    ASSERT_NABTO_EC(ec);

    ec = nabto_device_set_device_id(device, CONFIG_SIMPLE_STREAM_DEVICE_ID);
    ASSERT_NABTO_EC(ec);

#if defined(CONFIG_NABTO_MDNS)
    ec = nabto_device_enable_mdns(device);
    ASSERT_NABTO_EC(ec);
#endif

    ec = nabto_device_add_server_connect_token(device, "demosct");
    ASSERT_NABTO_EC(ec);

    NabtoDeviceFuture* future = nabto_device_future_new(device);
    __ASSERT(future != NULL, "Future is null");

    nabto_device_start(device, future);
    ec = nabto_device_future_wait(future);
    ASSERT_NABTO_EC(ec);

    LOG_INF("Nabto Device has been started");

    NabtoDeviceListener* listener = nabto_device_listener_new(device);
    __ASSERT(listener != NULL, "Listener is NULL");

    ec = nabto_device_stream_init_listener(device, listener, ECHO_STREAM_PORT);
    ASSERT_NABTO_EC(ec);

    LOG_INF("Echoing streams on port %d", ECHO_STREAM_PORT);

    while (true) {
        NabtoDeviceStream* stream;
        nabto_device_listener_new_stream(listener, future, &stream);
        ec = nabto_device_future_wait(future);
        if (ec != NABTO_DEVICE_EC_OK) {
            break;
        }

        struct echo_stream* s = k_calloc(1, sizeof(*s));
        NabtoDeviceFuture* acceptFuture = nabto_device_future_new(device);
        if (s == NULL || acceptFuture == NULL) {
            LOG_ERR("Out of memory, dropping stream");
            k_free(s);
            nabto_device_future_free(acceptFuture);
            nabto_device_stream_free(stream);
            continue;
        }
        s->device = device;
        s->stream = stream;
        nabto_device_stream_accept(stream, acceptFuture);
        nabto_device_future_set_callback(acceptFuture, accepted, s);
    }

    nabto_device_listener_free(listener);
    nabto_device_future_free(future);
    return 0;
}
