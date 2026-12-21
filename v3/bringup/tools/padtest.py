"""Check from the chip whether nRF9151 GPIO pads are soldered to their board nets (works with any firmware).
Charge a pin to 1 (or 0), release it as a plain input and time how long the level holds: a pad with a resistor
on it flips at once, an open pad keeps its charge for ~100 ms or more. The target is reset at the end.
USB-C must be plugged in for the P0.25/P0.31 rows to mean anything."""
import time, logging
logging.disable(logging.WARNING)
from pyocd.core.helpers import ConnectHelper

G = 0x40842000
OUT, OUTSET, OUTCLR, IN = G + 0x504, G + 0x508, G + 0x50C, G + 0x510
PINS = (  # pin, description, expected behaviour when the pad is soldered
    (5, 'P0.05 DRV     (R8 100k to GND)', '1 -> flips at once'),
    (19, 'P0.19 LED_EN  (R17 100k to GND)', '1 -> flips at once'),
    (25, 'P0.25 UART_RX (R13 10k from CP2102N TX)', '0 -> flips at once (USB plugged)'),
    (31, 'P0.31 USB_DET (R15/R16 divider from VBUS)', '0 -> flips at once (USB plugged)'),
    (20, 'P0.20         (not routed, reference)', 'holds both ways'),
)

with ConnectHelper.session_with_chosen_probe(target_override='nrf91') as s:
    t = s.target
    t.halt()
    t.write32(0x40008500, 0)  # UARTE0 off so the GPIO owns P0.25

    def run(pin, start):
        cnf = G + 0x700 + 4 * pin
        t.write32(OUTSET if start else OUTCLR, 1 << pin)
        t.write32(cnf, 0x3)  # output, input buffer off
        time.sleep(0.01)
        t.write32(cnf, 0x0)  # input, no pull
        t0 = time.time()
        while time.time() - t0 < 1.0:
            if (t.read32(IN) >> pin) & 1 != start:
                return 'flips after %.0f ms' % ((time.time() - t0) * 1000)
        return 'holds %d for 1 s' % start

    for pin, name, want in PINS:
        print('%-44s 1 -> %-20s | 0 -> %-20s expect: %s' % (name, run(pin, 1), run(pin, 0), want), flush=True)
    t.reset()
