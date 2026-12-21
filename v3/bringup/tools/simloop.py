"""Switch the SIM interface on/off repeatedly (CFUN=41/40) so its lines can be checked with a multimeter.
python simloop.py [seconds]   (default 600). VCC, RST and I/O at the card should jump; CLK reads a few tenths of a volt."""
import sys, time, logging
logging.disable(logging.WARNING)
from swd import symbols, session

sym = symbols()
with session() as s:
    t = s.target

    def at(c):
        t.write_memory_block8(sym['atbox_cmd'], list(c.encode() + b'\0'))
        seq = (t.read32(sym['atbox_seq']) + 1) & 0xffffffff
        t.write32(sym['atbox_seq'], seq)
        end = time.time() + 10
        while t.read32(sym['atbox_done']) != seq and time.time() < end:
            time.sleep(0.02)

    end = time.time() + float(sys.argv[1] if len(sys.argv) > 1 else 600)
    n = 0
    while time.time() < end:
        at('AT+CFUN=41'); time.sleep(0.4); at('AT+CFUN=40'); time.sleep(0.05); n += 1
    print('activations:', n)
