# Keychain v3 firmware (nRF9151, nRF Connect SDK v3.4.3)

Same behaviour, relay server (`/server`) and line protocol (`/firmware/keychain/protocol.h`)
as v1/v2. Only the hardware is new.

| You do | Your keychain | Partner's keychain |
|---|---|---|
| short press (< 0.5 s) | 2 blips + green flash = the server has it | vibrates 3x, heart glows pink and fades |
| long press, or a tapped rhythm (up to 10 presses, ends 1.5 s after the last release) | 2 blips + green flash | replays the rhythm on the motor and the heart |
| anything, but sending failed twice | 0.8 s buzz + red heart | — |
| power on | 1 blip + pink flash | — |

- **LTE-M first, NB-IoT fallback**, 1NCE APN `iot.1nce.net`. One TCP connection to the relay stays
  open. PSM is off (it would make the keychain unreachable). eDRX 20.48 s keeps the modem idle,
  so a push from the server arrives within ~20 s.
- **PING `<battery mV>`** every 5 min (the modem measures the battery, `AT%XVBAT`). Reconnects back off
  8 s → 30 s → 1 min → 5 min → 10 min. A hardware watchdog resets the chip if the loop stalls for 15 min.
- **Heart:** 15 × WL-ICLED over I2S (exact datasheet timing). The LED supply (U6) is cut whenever the heart is dark.
- **USB-C:** while USB is plugged in, the UART to the CP2102N carries the log, a shell, and
  firmware updates (mcumgr). While it's unplugged the UART is suspended, so nothing leaks into the CP2102N.
- Board pins: `keychain_v3.dtsi` and `boards/nrf9151dk_nrf9151_ns.overlay`. The build target is the
  nRF9151 DK, the same chip, with the DK's own parts removed and ours mapped.

## One-time setup (Linux)

Already done on this machine: NCS v3.4.3 lives in `~/ncs` (Python venv `~/ncs/.venv`), and the Zephyr SDK is in `~/zephyr-sdk-*`.
To set it up on another machine:

```sh
pipx install uv && uv venv -p 3.12 ~/ncs/.venv && . ~/ncs/.venv/bin/activate
uv pip install west ninja
west init -m https://github.com/nrfconnect/sdk-nrf --mr v3.4.3 ~/ncs && cd ~/ncs && west update --narrow -o=--depth=1
uv pip install -r zephyr/scripts/requirements.txt -r nrf/scripts/requirements.txt -r bootloader/mcuboot/scripts/requirements.txt
west zephyr-export && west sdk install -t arm-zephyr-eabi
```

## Configure and build

```sh
cp device.conf.example device1.conf     # git-ignored; set ID 1, token, server host/port
cp device.conf.example device2.conf     # ID 2, the other token
. ~/ncs/.venv/bin/activate && export ZEPHYR_BASE=~/ncs/zephyr
west build -p -b nrf9151dk/nrf9151/ns -d build-1 . -- -DEXTRA_CONF_FILE=device1.conf
west build -p -b nrf9151dk/nrf9151/ns -d build-2 . -- -DEXTRA_CONF_FILE=device2.conf
```

Outputs per build: `mcuboot/zephyr/zephyr.hex` (bootloader) and
`firmware/zephyr/zephyr.signed.hex` (TF-M + app, signed), plus `firmware/zephyr/zephyr.signed.bin` for USB updates.

## First flash: Raspberry Pi Pico as the SWD probe

See `../PROGRAMMING.md` for the Pico firmware and the wiring. Then:

```sh
pyocd erase --chip -t nrf91                 # unlocks a new (read-protected) chip
pyocd flash -t nrf91 build-1/mcuboot/zephyr/zephyr.hex build-1/firmware/zephyr/zephyr.signed.hex
```

pyOCD has no nRF9151 target. `nrf91` (built for the nRF9160) uses the same flash controller,
memory map and unlock. If it fails, see "If the Pico doesn't work" in PROGRAMMING.md.

## Updates over USB-C

```sh
mcumgr --conntype serial --connstring "dev=/dev/ttyUSB0,baud=115200" image upload build-1/firmware/zephyr/zephyr.signed.bin
mcumgr --conntype serial --connstring "dev=/dev/ttyUSB0,baud=115200" reset
```

The new image confirms itself when it boots. Log: `picocom -b 115200 /dev/ttyUSB0`. Forced recovery: hold the side button while connecting the battery.

## Tuning on real hardware

- `CONFIG_KEYCHAIN_MOTOR_DUTY` (75 %), `CONFIG_KEYCHAIN_LED_BRIGHTNESS` (60/255), and
  `CONFIG_KEYCHAIN_HEARTBEAT_MIN` (5 min) can be set in `deviceN.conf`.
- The heartbeat must stay below the server's `idle_timeout_s` (20 min) and below the operator's NAT
  timeout. If pushes stop arriving after a quiet period, lower it.
- 1NCE may refuse eDRX. The keychain still works, but idle current is higher. Check with `AT+CEDRXRDP` in the shell (`at` command).

## Not tested yet (needs the assembled board)

It builds cleanly, and the protocol and relay tests pass. On the first board, check:
- pyOCD + Pico flashing with the nRF9151.
- Heart colour order (GRB per the datasheet) and the I2S timing on a scope.
- Suspending the UART while USB is out.
- 1NCE LTE-M attach.
- Idle current.
