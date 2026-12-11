#include <zephyr/net/net_if.h>
#include <zephyr/settings/settings.h>

#include <nabto/nabto_device_test.h>
#include <nabto/nabto_device_experimental.h>
#include <nabto/nabto_device_zephyr.h>

#include <nn/log.h>

#include "thermostat_iam.h"
#include "thermostat_state.h"
#include "thermostat_state_file_backend.h"

#if IS_ENABLED(CONFIG_SETTINGS_FILE)
#include <zephyr/fs/fs.h>
#include <zephyr/fs/littlefs.h>
#endif

#include <stdio.h>

LOG_MODULE_REGISTER(main);

#define STORAGE_PARTITION	storage_partition
#define STORAGE_PARTITION_ID	FIXED_PARTITION_ID(STORAGE_PARTITION)

#define ASSERT_NABTO_EC(ec) __ASSERT(ec == NABTO_DEVICE_EC_OK, "Call failed %s", nabto_device_error_get_message(ec))

static void init_fs()
{
#if IS_ENABLED(CONFIG_SETTINGS_FILE)
    int rc;
    FS_LITTLEFS_DECLARE_DEFAULT_CONFIG(cstorage);

    /* mounting info */
    static struct fs_mount_t littlefs_mnt = {
        .type = FS_LITTLEFS,
        .fs_data = &cstorage,
        .storage_dev = (void *)STORAGE_PARTITION_ID,
        .mnt_point = "/ff"};

    rc = fs_mount(&littlefs_mnt);
    if (rc != 0)
    {
        printk("mounting littlefs error: [%d]\n", rc);
    }
    else
    {
        printk("FS initialized: OK\n");
    }
#endif
}

void create_directories()
{
    int ec;
    ec = fs_mkdir("/ff/nabto");
    __ASSERT(ec == 0 || ec == -EEXIST, "%s", strerror(-ec));
    ec = fs_mkdir("/ff/nabto/state");
    __ASSERT(ec == 0 || ec == -EEXIST, "%s", strerror(-ec));
#if IS_ENABLED(CONFIG_SETTINGS_FILE)
    // The settings file backend does not create the file's directory, and
    // without it every settings save fails.
    char settingsDir[] = CONFIG_SETTINGS_FILE_PATH;
    char* slash = strrchr(settingsDir, '/');
    if (slash != NULL && slash != settingsDir) {
        *slash = '\0';
        ec = fs_mkdir(settingsDir);
        __ASSERT(ec == 0 || ec == -EEXIST, "%s", strerror(-ec));
    }
#endif
}

static const char* iamStateFile = "/ff/nabto/state/thermostat_iam_state.json";
static const char* thermostatStateFile = "/ff/nabto/state/thermostat_state.json";

int main(void)
{
    init_fs();

    create_directories();

    // Registers the settings file backend, used by the Nabto private key
    // functions and the settings shell. It needs the mounted file system.
    int status = settings_subsys_init();
    if (status != 0) {
        LOG_ERR("Cannot init settings: %s", strerror(-status));
        return 1;
    }

    struct net_if *iface;
    iface = net_if_get_default();

#if CONFIG_NET_DHCPV4
    net_dhcpv4_start(iface);
#endif

    NabtoDeviceError ec;

    NabtoDevice* device = nabto_device_zephyr_get_default_instance();

    __ASSERT(device != NULL, "Device is NULL");

    // The key from CONFIG_THERMOSTAT_PRIVATE_KEY if it is set, otherwise this device's own
    // key, created on the first boot and kept in settings.
    if (strlen(CONFIG_THERMOSTAT_PRIVATE_KEY) > 0) {
        // Checked at run time, not with __ASSERT, so a bad key is reported
        // even when CONFIG_ASSERT is off.
        uint8_t key[32];
        if (strlen(CONFIG_THERMOSTAT_PRIVATE_KEY) != 2 * sizeof(key) ||
            hex2bin(CONFIG_THERMOSTAT_PRIVATE_KEY, strlen(CONFIG_THERMOSTAT_PRIVATE_KEY), key, sizeof(key)) != sizeof(key)) {
            LOG_ERR("CONFIG_THERMOSTAT_PRIVATE_KEY must be 64 hex characters");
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

    if (strlen(CONFIG_THERMOSTAT_PRODUCT_ID) == 0 || strlen(CONFIG_THERMOSTAT_DEVICE_ID) == 0) {
        LOG_ERR("Set CONFIG_THERMOSTAT_PRODUCT_ID and CONFIG_THERMOSTAT_DEVICE_ID to a device created in the Nabto Cloud Console with the fingerprint above, see the README");
        return 1;
    }
    ec = nabto_device_set_product_id(device, CONFIG_THERMOSTAT_PRODUCT_ID);
    ASSERT_NABTO_EC(ec);

    ec = nabto_device_set_device_id(device, CONFIG_THERMOSTAT_DEVICE_ID);
    ASSERT_NABTO_EC(ec);

    ec = nabto_device_enable_mdns(device);
    if (ec == NABTO_DEVICE_EC_OK) {
        ec = nabto_device_mdns_add_subtype(device, "thermostat");
    } else {
        LOG_WRN("mDNS is not available: %s", nabto_device_error_get_message(ec));
    }

    ec = nabto_device_add_server_connect_token(device, "demosct");
    ASSERT_NABTO_EC(ec);

    NabtoDeviceFuture* future = nabto_device_future_new(device);
    __ASSERT(future != NULL, "Future is null");

    nabto_device_start(device, future);
    ec = nabto_device_future_wait(future);
    ASSERT_NABTO_EC(ec);

    LOG_INF("Nabto Device has been started");

    struct nm_fs fileImpl = nm_fs_zephyr_get_impl();

    struct thermostat_iam thermostatIam;
    // Demo only: on the first boot this writes the SDK example's default
    // IAM state, where anyone on the local network can pair and every
    // paired user becomes Administrator. See "Thermostat pairing" in the
    // README.
    thermostat_iam_init(&thermostatIam, device, &fileImpl, iamStateFile, NULL);
    if (!thermostat_iam_load_state(&thermostatIam)) {
        LOG_ERR("Could not load the IAM state from %s", iamStateFile);
#if !defined(CONFIG_NABTO_MDNS)
        // nm_iam_load_state publishes the friendly name as an mDNS TXT
        // record, and fails when the device has no mDNS.
        LOG_ERR("The IAM module needs mDNS, see CONFIG_NABTO_MDNS");
#endif
        return 1;
    }

    struct thermostat_state state;
    struct thermostat_state_file_backend thermostatStateFileBackend;
    thermostat_state_file_backend_init(&thermostatStateFileBackend, &state, &fileImpl, thermostatStateFile);

    struct thermostat t;
    thermostat_init(&t, device, &thermostatIam.iam, &state, NULL);
    // Restore power, mode and target from the last run; creates the file
    // with defaults on the first boot.
    if (!thermostate_state_file_backend_load_data(&thermostatStateFileBackend, NULL)) {
        LOG_ERR("Could not load the thermostat state from %s", thermostatStateFile);
        return 1;
    }

    while (true) {
        k_sleep(K_SECONDS(1));
    }

}
