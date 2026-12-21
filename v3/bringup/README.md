# v3 bring-up

Firmware and SWD tools used to bring up the first assembled v3 board on 2026-12-21.
Everything here works over the Pico SWD probe alone, so a flaky USB-serial chip doesn't block you.

- `firmware/`: the earlier v3 firmware (commit 68a2d4d) plus bring-up changes. It fits in flash; the current
  `v3/firmware` (TLS 1.3) is still ~66 KB too big. Bring-up behaviour:
  - the heart is resent pink every 200 ms (WS2812s power up dark, so a late LED supply still shows);
  - `main()` doesn't connect to the server (`atbox_hold_net = true`);
  - AT mailbox (`atbox_*` in `src/main.c`) for `tools/atx.py`;
  - logs over RTT (`rtt.conf`), and shell wildcards off so `at AT+CEREG?` works over USB;
  - shell commands `heart <r> <g> <b>` and `motor <0|1>`.
- `tools/`: Python scripts run with pyOCD's Python (`~/.local/share/pipx/venvs/pyocd/bin/python`).

## Build and flash

```sh
cd v3/bringup/firmware
cp device.conf.example device1.conf          # gitignored
. ~/ncs/.venv/bin/activate && export ZEPHYR_BASE=~/ncs/zephyr
west build -p always -b nrf9151dk/nrf9151/ns . -- -DEXTRA_CONF_FILE="device1.conf;rtt.conf"
#   board 1 only (LED_EN bodge wire, see below): add -DEXTRA_DTC_OVERLAY_FILE=board1-bodge.overlay

# The nRF9151 locks its debug port again after every power loss (battery unplugged).
# Unlocking means a full erase, so always flash bootloader + app together afterwards:
pyocd erase --chip -t nrf91 -O auto_unlock=true
pyocd flash -t nrf91 build/mcuboot/zephyr/zephyr.hex build/firmware/zephyr/zephyr.signed.hex
```

## Modem firmware (once per board)

New nRF9151s ship with the production test image `mfw-pti_nrf91x1_*`. It can't attach to a network, and
`lte_lc` crashes it (`Modem has crashed, reason 0xfff`). Install the normal modem firmware over SWD
(zip from Nordic's nRF9151 download page):

```sh
pyocd cmd -t nrf91 -c "nrf91-update-modem-fw -f mfw_nrf91x1_2.0.4.zip"   # takes a few minutes, keep power on
```

`AT+CGMR` should then answer `mfw_nrf91x1_2.0.4`. Note: `%XGPIOTEST` (SIM pins as GPIO) exists only in the
production test image.

## Tools (`tools/`)

| Script | What it does |
|---|---|
| `padtest.py` | Checks from the chip whether the module's GPIO pads are soldered: it charges each pin, releases it and times the hold. Works with any firmware; resets the target at the end. Run it on every new board right after reflow. |
| `atx.py "AT+CGMR" "AT+CFUN=41" "sleep 3" "AT%XSIM?"` | AT console over SWD (bring-up firmware). |
| `rtt.py [seconds] [--noreset]` | Firmware log over SWD. |
| `simloop.py [seconds]` | Switches the SIM interface on/off (`CFUN=41/40`) so a multimeter can check VCC/RST/CLK/I/O at the card. |

The tools find symbols via `ELF` (default `firmware/build/firmware/zephyr/zephyr.elf`) and `NM`
(default `~/zephyr-sdk-1.0.1/gnu/arm-zephyr-eabi/bin/arm-zephyr-eabi-nm`).

## Board 1 status

| Part | State |
|---|---|
| Power, MCUboot → TF-M → app, button, modem (mfw 2.0.4) | OK |
| UART to CP2102N | works after resoldering R12/R13 and removing the RX pull-up, but U5 keeps dropping off USB (`cp210x ... -71`) |
| LGA pad 80 (P0.19, LED_EN) | open; bodge wire R8 left end → R17 left end + `board1-bodge.overlay` |
| LGA pad 50 (P0.31, USB_DET) | open |
| LGA pad 18 (SIM_CLK) | almost certainly open: CLK stays at 0 V at the card while VCC/RST/I/O toggle; `%XSIM: 0,9` |
| D6 | rotated (placed like D5), so D7–D17 stay dark |
| C13, U4, SIM holder, motor | not fitted |

The open pads are on three different edges of the module, which points to uneven paste rather than a tilted
module. A soldering iron can't fix them: the board pads end ~0.2 mm inside the module body. To rework: take the
module off with hot air, clean both sides flat, print paste onto the module upside down using the board stencil
turned upside down (the mirrored pattern matches), then reflow and run `padtest.py`.

### SIM without a holder

Wires to the J3 pads. Bottom side facing you, USB-C down, the row of 6 pads, from the left:
I/O, CLK, VPP (no trace, leave free), RST, GND, VCC. The round `SIM` pad near the right edge is also VCC.
On the card (contacts facing you, cut corner bottom-right):

```
VCC  GND
RST  VPP
CLK  I/O
```
