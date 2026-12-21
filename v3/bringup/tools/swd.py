"""Shared helpers: find firmware symbols and open a pyOCD session without halting the target."""
import os, subprocess
from pathlib import Path
from pyocd.core.helpers import ConnectHelper

ELF = Path(os.environ.get('ELF', Path(__file__).resolve().parent.parent / 'firmware/build/firmware/zephyr/zephyr.elf'))
NM = os.environ.get('NM', os.path.expanduser('~/zephyr-sdk-1.0.1/gnu/arm-zephyr-eabi/bin/arm-zephyr-eabi-nm'))


def symbols():
    out = subprocess.run([NM, str(ELF)], capture_output=True, text=True, check=True).stdout
    return {f[2]: int(f[0], 16) for f in (l.split() for l in out.splitlines()) if len(f) == 3}


def session():
    # 'attach' keeps the CPU running; the default would halt it while we poll
    return ConnectHelper.session_with_chosen_probe(target_override='nrf91', options={'connect_mode': 'attach'})
