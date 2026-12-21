"""AT console over SWD (no USB needed): python atx.py "AT+CGMR" "AT+CFUN=41" "sleep 3" "AT%XSIM?"
Needs the bring-up firmware (atbox_* mailbox in src/main.c)."""
import sys, time, logging
logging.disable(logging.WARNING)
from swd import symbols, session

sym = symbols()
with session() as s:
    t = s.target
    for c in sys.argv[1:]:
        if c.startswith('sleep '):
            time.sleep(float(c.split()[1]))
            continue
        t.write_memory_block8(sym['atbox_cmd'], list(c.encode() + b'\0'))
        seq = (t.read32(sym['atbox_seq']) + 1) & 0xffffffff
        t.write32(sym['atbox_seq'], seq)
        end = time.time() + 30
        while t.read32(sym['atbox_done']) != seq and time.time() < end:
            time.sleep(0.05)
        if t.read32(sym['atbox_done']) != seq:
            print(f'> {c}\n  TIMEOUT', flush=True)
            continue
        err = t.read32(sym['atbox_err'])
        err = err - (1 << 32) if err & 0x80000000 else err
        raw = bytes(t.read_memory_block8(sym['atbox_resp'], 2048)).split(b'\0')[0].decode(errors='replace').strip()
        print(f'> {c}   [err={err}]\n  ' + raw.replace('\r\n', '\n  '), flush=True)
