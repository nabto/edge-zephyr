#include <zephyr/net/net_if.h>
#include <zephyr/settings/settings.h>

#include <nabto/nabto_device_test.h>
#include <nabto/nabto_device_experimental.h>
#include <nabto/nabto_device_zephyr.h>

#include <stdio.h>

LOG_MODULE_REGISTER(main);


static const char* coapPath[] = { "hello-world", NULL };
static const char* helloWorld = "Hello World from zephyr";

#define ASSERT_NABTO_EC(ec) __ASSERT(ec == NABTO_DEVICE_EC_OK, "Call failed %s", nabto_device_error_get_message(ec))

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


    struct net_if *iface;
    iface = net_if_get_default();

#if CONFIG_NET_DHCPV4
    net_dhcpv4_start(iface);
#endif

    NabtoDeviceError ec;

    NabtoDevice* device = nabto_device_zephyr_get_default_instance();

    __ASSERT(device != NULL, "Device is NULL");

    // The key from CONFIG_SIMPLE_COAP_PRIVATE_KEY if it is set, otherwise this device's own
    // key, created on the first boot and kept in settings.
    if (strlen(CONFIG_SIMPLE_COAP_PRIVATE_KEY) > 0) {
        // Checked at run time, not with __ASSERT, so a bad key is reported
        // even when CONFIG_ASSERT is off.
        uint8_t key[32];
        if (strlen(CONFIG_SIMPLE_COAP_PRIVATE_KEY) != 2 * sizeof(key) ||
            hex2bin(CONFIG_SIMPLE_COAP_PRIVATE_KEY, strlen(CONFIG_SIMPLE_COAP_PRIVATE_KEY), key, sizeof(key)) != sizeof(key)) {
            LOG_ERR("CONFIG_SIMPLE_COAP_PRIVATE_KEY must be 64 hex characters");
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

    if (strlen(CONFIG_SIMPLE_COAP_PRODUCT_ID) == 0 || strlen(CONFIG_SIMPLE_COAP_DEVICE_ID) == 0) {
        LOG_ERR("Set CONFIG_SIMPLE_COAP_PRODUCT_ID and CONFIG_SIMPLE_COAP_DEVICE_ID to a device created in the Nabto Cloud Console with the fingerprint above, see the README");
        return 1;
    }
    ec = nabto_device_set_product_id(device, CONFIG_SIMPLE_COAP_PRODUCT_ID);
    ASSERT_NABTO_EC(ec);

    ec = nabto_device_set_device_id(device, CONFIG_SIMPLE_COAP_DEVICE_ID);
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

    ec = nabto_device_coap_init_listener(device, listener, NABTO_DEVICE_COAP_GET, coapPath);
    ASSERT_NABTO_EC(ec);

    while(true)
    {
        NabtoDeviceCoapRequest* coapRequest;
        nabto_device_listener_new_coap_request(listener, future, &coapRequest);

        ec = nabto_device_future_wait(future);
        if (ec != NABTO_DEVICE_EC_OK) {
            break;
        } else
        {
            nabto_device_coap_response_set_code(coapRequest, 205);
            nabto_device_coap_response_set_content_format(coapRequest, NABTO_DEVICE_COAP_CONTENT_FORMAT_TEXT_PLAIN_UTF8);

            if (nabto_device_coap_response_set_payload(coapRequest, helloWorld, strlen(helloWorld)) == NABTO_DEVICE_EC_OK)
            {
                nabto_device_coap_response_ready(coapRequest);
            }
            LOG_INF("Responded to CoAP request\n");
            nabto_device_coap_request_free(coapRequest);
        }
    }

    nabto_device_listener_free(listener);
    nabto_device_future_free(future);
    return 0;
}
