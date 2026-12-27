#!/usr/bin/env python3
"""Compile dts/tb375fc.dts (with soc/mt6897/dts include dir) into build/tb375fc/tb375fc.dtb.

Run by `unixnu build firmware` as a [firmware] preflight with cwd at the build tree and
UNIXNU_UEFI / UNIXNU_DEVICE in the environment. Writes only inside the build tree.
"""
import os
import subprocess
import sys
from pathlib import Path


def main():
    device = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
    tree = Path.cwd()
    dts = device / 'dts/tb375fc.dts'
    include = device / 'soc/mt6897/dts'
    out = tree / 'build/tb375fc/tb375fc.dtb'
    out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-i', str(include), '-o', str(out), str(dts)], check=True)
    print(f'tb375fc dtb: {out} ({out.stat().st_size} bytes)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
