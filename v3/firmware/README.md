# Keychain v3 firmware (nRF9151, Zephyr / nRF Connect SDK)

This is a C firmware sketch for the v3 keychain. It targets the Nordic
**nRF9151** using **Zephyr RTOS** from **nRF Connect SDK (NCS) v3.4.3**,
built with sysbuild, TF-M, and MCUboot. The nRF9151 has LTE-M/NB-IoT and GNSS,
but no Bluetooth LE radio.

The firmware implements Part 1 from `../SOFTWARE_PLAN.md` only:

- outbound LTE-M/NB-IoT connection to the Go relay;
- TLS 1.3 with normal CA and hostname verification;
- `HELLO` authentication and `HELLO_OK` handling;
- button debounce and `PRESSED` / `RELEASED` frames;
- 2.5 s `PRESSED` refresh while held;
- 7.5 s remote fail-safe and immediate release handling;
- 120 s idle `KEEPALIVE`;
- relay ACK timeout and reconnect backoff with jitter;
- 15-LED pink heart with load-switch power control;
- low-battery shutdown at 3.4 V and USB recovery;
- hardware watchdog, persistent boot counter, MCUboot confirmation;
- firmware updates over the CP2102N UART using MCUboot / mcumgr.

Animations, local LED feedback, the motor, telemetry, Find mode, and LTE OTA
are deliberately not implemented yet.

## Code layout

| File | Role |
|---|---|
| `src/main.c` | Initialisation, main loop, network/date/battery state, reconnects |
| `src/io.c` | Button debounce, USB detect, heart LED load switch and strip |
| `src/transport.c` | Native TLS socket, DNS, `HELLO` handshake, framed I/O |
| `src/identity.c` | Hex parsing for device ID, group ID and token |
| `src/protocol.c` | 36-byte big-endian wire format and stream parser |
| `src/remote_tracker.c` | Remote sender state, sequence handling, 7.5 s expiry |
| `src/sender_state.c` | Session/sequence generation, refresh, ACK and keepalive |
| `tests/host/` | Portable host tests for the four non-Zephyr modules |

The main loop runs at roughly 25 ms. Blocking DNS/TCP/TLS setup happens only
while disconnected, with the heart forced off; the watchdog timeout is 10
minutes, which covers the modem's connection timeout.

## Board and pin mapping

The app overlay is `boards/nrf9151dk_nrf9151_ns.overlay`; MCUboot uses
`sysbuild/mcuboot/app.overlay`. Both include `keychain_v3.dtsi`, which removes
the nRF9151 DK peripherals that conflict with the custom board.

| Function | Pin |
|---|---|
| Side button (active low, pull-up) | `P0.30` |
| USB present (active high) | `P0.31` |
| Heart LED power switch `U6` (active high) | `P0.19` |
| Heart data through `U7` | `P0.06` (I2S, 15 x WS2812-compatible LEDs) |
| CP2102N UART TX / RX | `P0.24` / `P0.25` |

The LED load switch has a hardware pull-down, so the heart stays off while the
chip is in reset. The firmware also drives it off before configuring anything
else.

## Configure a device

Create a git-ignored config for each keychain. The device ID and group ID are
8 random bytes (16 hex characters). The token is 32 random bytes (64 hex
characters). These values must match the relay's `config.json`.

```sh
cp device.conf.example device1.conf
python3 -c 'import secrets; print("id:", secrets.token_hex(8)); print("token:", secrets.token_hex(32))'
```

Edit `device1.conf`:

```conf
CONFIG_KEYCHAIN_DEVICE_ID="<16 hex chars, unique per keychain>"
CONFIG_KEYCHAIN_GROUP_ID="<16 hex chars, same for both keychains in a pair>"
CONFIG_KEYCHAIN_TOKEN="<64 hex chars, matches relay config>"
CONFIG_KEYCHAIN_NAME="Alice"
CONFIG_KEYCHAIN_RELAY_HOST="<reachable relay hostname or IPv4>"
CONFIG_KEYCHAIN_RELAY_PORT=9443
CONFIG_KEYCHAIN_TLS_HOSTNAME="<hostname in the relay certificate SAN>"
CONFIG_KEYCHAIN_LED_BRIGHTNESS=60
```

`device*.conf` is ignored by git. Never commit a real token or paste it into
logs.

## Build

Use NCS v3.4.3 and the Zephyr SDK. The local setup used for this project is
`~/ncs` with Python environment `~/ncs/.venv`. On a new machine:

```sh
pipx install uv && uv venv -p 3.12 ~/ncs/.venv && . ~/ncs/.venv/bin/activate
uv pip install west ninja
west init -m https://github.com/nrfconnect/sdk-nrf --mr v3.4.3 ~/ncs
cd ~/ncs && west update --narrow -o=--depth=1
uv pip install -r zephyr/scripts/requirements.txt -r nrf/scripts/requirements.txt -r bootloader/mcuboot/scripts/requirements.txt
west zephyr-export && west sdk install -t arm-zephyr-eabi
```

Then build from this directory:

```sh
. ~/ncs/.venv/bin/activate
export ZEPHYR_BASE=~/ncs/zephyr
west build -p always -b nrf9151dk/nrf9151/ns . -- -DEXTRA_CONF_FILE=device1.conf
```

For a second board, use a separate build directory:

```sh
west build -p always -d build-2 -b nrf9151dk/nrf9151/ns . -- -DEXTRA_CONF_FILE=device2.conf
```

Outputs from the default `build/` directory:

- `build/mcuboot/zephyr/zephyr.hex` — MCUboot bootloader;
- `build/firmware/zephyr/zephyr.signed.hex` — signed TF-M + application image;
- `build/firmware/zephyr/zephyr.signed.bin` — signed image for mcumgr updates.

## First flash and USB updates

The first flash needs SWD because the board has no USB bootloader ROM. Follow
`../PROGRAMMING.md` for the Raspberry Pi Pico probe wiring and pyOCD commands.
Program the MCUboot hex and the signed firmware hex; keep the battery connected
and `VT` at 3.3 V during the first flash.

After the first flash, updates go over the CP2102N USB-C UART at 115200 baud:

```sh
mcumgr --conntype serial --connstring "dev=/dev/ttyUSB0,baud=115200" \
  image upload build/firmware/zephyr/zephyr.signed.bin
mcumgr --conntype serial --connstring "dev=/dev/ttyUSB0,baud=115200" reset
```

MCUboot confirms an image only after it boots through IO, identity, settings,
watchdog, and TLS credential initialisation. A broken image is not confirmed
and reverts if a previous valid image exists.

Forced serial recovery has two paths:

- hold the side button while powering up (the `mcuboot-button0` alias points to
  the side button);
- or start an mcumgr command within 500 ms of reset.

There is no CP2102N auto-reset wire. Use the `RST` pad or a power cycle to get
back into the bootloader. The app enables UART logs and shell, but UART log
backends are disabled so log text cannot corrupt SMP/mcumgr frames. For bench
debugging, use RTT or temporarily enable a log backend while keeping mcumgr
idle.

## TLS and development certificates

`certs/ca.crt` is the local development CA:

- subject: `CN=keychain-relay-dev-ca`;
- key: ECDSA P-256;
- validity: 2026-12-17 to 2027-12-17;
- relay certificate SANs: `relay.local`, `localhost`, `127.0.0.1`, `::1`.

The development hostname `relay.local` will not resolve on real LTE. Before
field testing, replace `certs/ca.crt` with the production CA, point
`CONFIG_KEYCHAIN_RELAY_HOST` and `CONFIG_KEYCHAIN_TLS_HOSTNAME` at a public
relay hostname, and ensure the relay certificate contains that hostname in its
SAN list. Never disable peer certificate verification in firmware.

## Power and timing settings

The defaults live in `Kconfig`:

| Setting | Default |
|---|---:|
| `CONFIG_KEYCHAIN_LOW_BATTERY_MV` | 3400 mV |
| `CONFIG_KEYCHAIN_LED_BRIGHTNESS` | 60 / 255 |
| `CONFIG_KEYCHAIN_WATCHDOG_MS` | 600000 ms |
| `CONFIG_DATE_TIME_MODEM` | enabled |
| `CONFIG_LTE_PSM_REQ` | disabled |
| `CONFIG_LTE_EDRX_REQ` | enabled, shortest requested cycle |

The modem measures battery voltage with `AT%XVBAT` through the NCS
`modem_battery` library. The firmware reads it every 30 s once L4 is connected.
Below 3.4 V (and with USB absent), it turns the heart off, closes TLS, brings
the network down, and latches that state until USB power is present again.

## Host tests

The protocol/state modules are portable C and have no Zephyr dependency. Run
them with:

```sh
make -C v3/firmware/tests/host
```

The tests cover hex parsing, frame encoding/validation, fragmented and
coalesced stream parsing, malformed frames, remote session/sequence ordering,
multi-sender aggregation, the 7.5 s fail-safe, sender refresh/ACK/release,
keepalive timing, reconnect resend, and reconnect backoff state transitions at
the state-machine level.

## Bring-up checklist and known risks

This tree was written without an NCS toolchain or assembled hardware in the
current environment, so the target build and hardware bring-up are still
unverified. Check these first:

1. Build with NCS v3.4.3 and confirm the non-secure application fits. The
   default nRF9151 layout gives the non-secure app 192 KB flash and 128 KB RAM
   with full TF-M. Native MbedTLS plus mcumgr/shell can be tight; check the
   linker report before adding features.
2. Check the I2S WS2812 timing and colour order on the real heart. The driver
   expects 15 pixels and the DTS overrides the DK's I2S pins.
3. Confirm the SIM initialises at 1.8 V, the APN (`iot.melita.io` by default),
   roaming data, LTE-M/NB-IoT attach, and time acquisition.
4. Confirm the relay certificate hostname matches
   `CONFIG_KEYCHAIN_TLS_HOSTNAME` and that MbedTLS accepts the CA.
5. Verify `PRESSED`/`RELEASED` end to end with two boards, including relay
   restart, lost ACK, and holding a button through reconnect.
6. Verify low-battery cutoff, USB recovery, watchdog reset, mcumgr upload, and
   forced MCUboot recovery.
7. Verify the UART at 115200 baud with the CP2102N and ensure mcumgr traffic is
   not mixed with application logging.
