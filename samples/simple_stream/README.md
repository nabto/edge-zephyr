# Simple stream

An echo service on a Nabto stream: a client opens a stream on port 42, and
the device writes back everything the client writes. When the client closes
its side of the stream, the device closes its side too.

The device handles several streams at once. Each stream is a chain of SDK
future callbacks (accept, then read and write until end of file, then close),
so the main thread only waits for new streams.

Set the device identity as described in the top-level README, with
`CONFIG_SIMPLE_STREAM_PRODUCT_ID` and `CONFIG_SIMPLE_STREAM_DEVICE_ID`.

## Running on native_sim

```
west build -p always -b native_sim/native/64 samples/simple_stream -- -DEXTRA_CONF_FILE="overlay-nsos.conf;my-device.conf"
west build -t run
```

## Running on stm32f746g_disco

```
west build -p always -b stm32f746g_disco samples/simple_stream -- -DEXTRA_CONF_FILE=my-device.conf
west flash
```

## Client

Open a stream on port 42 with the Nabto Edge Client SDK, using the server
connect token `demosct`:

```c
NabtoClientStream* stream = nabto_client_stream_new(connection);
nabto_client_stream_open(stream, future, 42);
```

Then anything written with `nabto_client_stream_write` comes back from
`nabto_client_stream_read_some`.
