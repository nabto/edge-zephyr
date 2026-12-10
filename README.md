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
