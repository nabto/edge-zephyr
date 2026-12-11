# install tools:

Follow the guide at https://docs.zephyrproject.org/latest/develop/getting_started/index.html

# Initialise project using git clone first

```
source ~/zephyrproject/.venv/bin/activate
west init -m git@github.com:nabto/edge-zephyr --mr main edge-zephyr
cd edge-zephyr
west update
```

# Demo application

Since we need to use MDNS and internet access for a good demo it is easier to
use a development board with Ethernet than using a qemu emulator and have the
hassle with trying to configure it to provide a good user experience.

```
west build -p always -b stm32f746g_disco samples/simple_coap
west flash
```

Open a terminal and use the zephyr shell.


# Device identity

The samples need a product ID and a device ID from the Nabto Cloud Console.
Put them in a conf file of your own in the sample's directory, e.g.
`samples/simple_coap/my-device.conf`:

```
CONFIG_SIMPLE_COAP_PRODUCT_ID="pr-..."
CONFIG_SIMPLE_COAP_DEVICE_ID="de-..."
```

(`CONFIG_THERMOSTAT_PRODUCT_ID` and `CONFIG_THERMOSTAT_DEVICE_ID` for the
thermostat, `CONFIG_SIMPLE_STREAM_PRODUCT_ID` and
`CONFIG_SIMPLE_STREAM_DEVICE_ID` for simple_stream) and add it to the build
with `-- -DEXTRA_CONF_FILE=my-device.conf`.
Separate several files with `;`, e.g.
`-- -DEXTRA_CONF_FILE="overlay-nsos.conf;my-device.conf"`.

On the first boot each device creates its own private key and keeps it in
settings. It logs the fingerprint at startup ("Device fingerprint: ..."),
also when the IDs are missing; register that fingerprint for the device in the
Console. To use a key of your own instead, set
`CONFIG_SIMPLE_COAP_PRIVATE_KEY` (or `CONFIG_THERMOSTAT_PRIVATE_KEY`,
`CONFIG_SIMPLE_STREAM_PRIVATE_KEY`) to 64
hex characters.

# Thermostat pairing (demo only)

On the first boot the thermostat writes the default IAM state of the SDK's
thermostat example to `/ff/nabto/state/thermostat_iam_state.json`:

- Local open pairing is on: anyone on the local network can pair.
- Password open pairing is on, with a random password and server connect
  token kept in the same file.
- Every user who pairs becomes Administrator, the only role besides Unpaired.

This makes the demo easy to try, but it is not a safe default for a product:
use local initial pairing or invitations, and roles with fewer rights for
users who are not owners. See
https://www.nabto.com/docs/developer/guides/iam/intro.html and
https://www.nabto.com/docs/developer/guides/iam/pairing.html. Delete the
state file to return to the defaults.

# Running on native_sim

native_sim runs Zephyr as a normal Linux program, which is the easiest way to
test the samples without hardware. The Zephyr shell is available on a
pseudotty, which is printed at startup. Connect to it with e.g.
`screen /dev/pts/17`.

## Preferred: host sockets (NSOS)

The preferred test configuration uses Native Simulator Offloaded Sockets
(NSOS). Zephyr's sockets are passed directly to the host's sockets, so no
network setup or root access is needed.

```
west build -p always -b native_sim/native/64 samples/simple_coap -- -DEXTRA_CONF_FILE=overlay-nsos.conf
west build -t run
```

The device attaches to the Nabto basestation, and clients can connect to it
remotely. Use the TAP setup below to test with Zephyr's own network stack, as
used on real hardware.

## Alternative: TAP interface

Without `overlay-nsos.conf` the samples use a TAP interface, `zeth`, with the
device at 192.0.2.1 and the host at 192.0.2.2. `./setup-net.sh` creates the
interface and NATs the device's traffic out through the interface of the
host's default route (use `--out <interface>` for another one). Pass
`user $USER` to allow running the sample without root. CTRL-c removes the
interface and the firewall rules and restores the IPv4 forwarding setting;
`start` and `stop` do the same in two steps.

```
sudo ./setup-net.sh user $USER
```

In another terminal:

```
west build -p always -b native_sim/native/64 samples/simple_coap
west build -t run
```


# Known limitations

Zephyr cannot half-close a TCP connection: `shutdown(SHUT_WR)` fails with
`ENOTSUP`, both in Zephyr's own TCP stack (Zephyr v3.7.2, and still in Zephyr
4.x) and with host sockets (NSOS). When a client
closes its side of a TCP tunnel, the service behind the tunnel therefore does
not see the end of the data until the whole connection is closed. Services
that answer before the client closes, such as HTTP, are not affected; a
service that waits for the end of its input before it answers will wait
until the tunnel is closed. The device logs this at info level.

# Building for Nordic Semiconductor Boards using nRF Connect SDK

The repository https://github.com/nabto/edge-zephyr-nrf contains samples for
Nordic Semiconductor based boards using the nRF Connect SDK.

# Disclaimer

The sample code, software libraries, command line tools, proofs of concept,
integrations, demos, templates and other related technology in this repository
(including any of the foregoing provided by Nabto personnel) are provided "as
is", without warranty of any kind, express or implied. Your use is governed by
the license in this repository and, where applicable, the relevant written
agreement between you and Nabto.

You are responsible for testing, securing and optimizing this code as
appropriate for production-grade use, based on your own quality control
practices and standards. This includes, but is not limited to, key and
credential management, secure storage of device and client keys, access
control, firmware updates and hardening of the target platform. Do not use
example keys, fingerprints, product IDs or device IDs from the samples in
production.

Deploying or running these samples may incur charges, for example for Nabto
Cloud Console usage or for third-party services such as cloud hosting.
