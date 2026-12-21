"""Read the firmware log over SWD (RTT): python rtt.py [seconds] [--noreset]"""
import sys, time, re, logging
logging.disable(logging.WARNING)
from swd import symbols, session

secs = float(next((a for a in sys.argv[1:] if not a.startswith('--')), 30))
cb = symbols()['_SEGGER_RTT']
with session() as s:
    t = s.target
    d = cb + 0x18  # up-buffer 0
    t.write32(d + 16, t.read32(d + 12))  # the RTT block survives a reset: skip old data
    if '--noreset' not in sys.argv:
        t.reset()
        time.sleep(0.05)
    end = time.time() + secs
    while time.time() < end:
        try:
            buf, size, wr, rd = (t.read32(d + o) for o in (4, 8, 12, 16))
        except Exception:
            time.sleep(0.05)
            continue
        if size == 0 or size > 0x10000 or wr == rd:
            time.sleep(0.05)
            continue
        data = bytes(t.read_memory_block8(buf + rd, wr - rd)) if wr > rd else \
            bytes(t.read_memory_block8(buf + rd, size - rd)) + bytes(t.read_memory_block8(buf, wr))
        t.write32(d + 16, wr)
        sys.stdout.write(re.sub(rb'\x1b\[[0-9;]*m', b'', data).decode(errors='replace'))
        sys.stdout.flush()
        time.sleep(0.02)
