#!/usr/bin/env python3
"""Build libTb375fcStubs.a with the XNU build's own compile record (method of UniXNU-uke build-boot-log.py).

Members: Tb375fcStubs.c (weak hooks of the sheng 27 patches), Tb375fcDiag.c (mrdump recorder) and
Tb375fcDiagGlue.c (boot_progress hook points -> recorder, patches/xnu-12377/tb375fc-diag-hooks.patch).
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/tb375fc-stubs'
OUT.mkdir(parents=True, exist_ok=True)
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'
KIT = ROOT / 'kits/tb375fc'
SOURCES = ['Tb375fcStubs.c', 'Tb375fcDiag.c', 'Tb375fcDiagGlue.c']

record = json.loads((ROOT / RECORD).read_text().strip().rstrip(','))
objects = []
for name in SOURCES:
    source, obj = KIT / name, OUT / (Path(name).stem + '.o')
    command, args, i = [], record['arguments'], 0
    while i < len(args):
        arg = args[i]
        if arg == record['file']:
            command.append(str(source))
        elif arg in ('-o', '-MF', '-MT', '-MJ'):
            if arg == '-o':
                command += ['-o', str(obj)]
            i += 1
        elif arg == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not arg.startswith('-W'):
            command.append(arg)
        i += 1
    command += ['-I', str(KIT), '-mgeneral-regs-only', '-Wall', '-Wextra', '-Werror']
    subprocess.run(command, cwd=record['directory'], check=True, timeout=120)
    objects.append(str(obj))
archive = OUT / 'libTb375fcStubs.a'
archive.unlink(missing_ok=True)
subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *objects], check=True, timeout=30)

digest = hashlib.sha256(archive.read_bytes()).hexdigest()
records = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
link_target = records / 'mach.development.bcm2837.unstripped.noctf'
stamp = records / '.tb375fc-stubs-link-input.json'
stamp_text = json.dumps({'archive_sha256': digest}, indent=2) + '\n'
prev = stamp.read_text() if stamp.is_file() else ''
if prev != stamp_text:
    link_target.unlink(missing_ok=True)
    with tempfile.NamedTemporaryFile(mode='w', dir=records, prefix=stamp.name + '.', delete=False) as tf:
        tmp = Path(tf.name)
        tf.write(stamp_text)
    os.replace(tmp, stamp)
    print(f'TB375FC stubs archive changed: invalidated {link_target}')
print(f'PASS: libTb375fcStubs.a ({digest[:12]})', ' '.join(SOURCES))
