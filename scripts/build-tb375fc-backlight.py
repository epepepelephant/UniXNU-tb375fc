#!/usr/bin/env python3
"""Build the TB375FC macOS 27.3 (26C5035r, arm64e) backlight archive.

Sources (package/backlight-m7):
  - Tb375fcBacklight.cpp       MT6897 disp_pwm0 + dual @0x36 I2C backlight, impersonating
                               AppleARMBacklight when backlight-control=1 (MIT, per-file SPDX)
  - Tb375fcBacklightProbe.cpp  non-late glue: preModLoad/postModLoad + start, gated on
                               boot-arg backlight=N (0 or absent = inert)

Output: build/tb375fc-backlight/libTb375fcBacklight.a

Wiring: package/Tb375fcUfs.cpp already calls tb375fc_backlight_probe() through a
weak_import (package/Tb375fcStubs.c carries the hidden weak default), so force-loading
this archive is the whole integration. Nothing is mapped and no PWM/I2C register is
touched without boot-arg backlight=1; see docs/port-gaps.md for the interaction with
package/macos-power (which also writes disp_pwm0 unless nopower=1).

Tb375fcBacklight.cpp's metaclass constructor is deferred (__mod_init_func ->
__mod_deferred) because the probe re-runs it by hand between OSMetaClass::preModLoad()
and postModLoad(); the probe object keeps the eager section layout.
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile


def load_helper(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    device = Path(os.environ["UNIXNU_DEVICE"]).resolve()
    tree = Path.cwd().resolve()
    records = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    cxx_rec = json.loads((records / "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json").read_text().strip().rstrip(","))
    build_mod = load_helper("tb375fc_backlight_compile", tree / "scripts/build-sheng-source-drivers.py")
    gop_mod = load_helper("tb375fc_backlight_gop", device / "scripts/build-tb375fc-macos-gop.py")

    out = tree / "build/tb375fc-backlight"
    out.mkdir(parents=True, exist_ok=True)
    archive = out / "libTb375fcBacklight.a"
    archive.unlink(missing_ok=True)

    pkg = device / "package/backlight-m7"
    includes = [pkg, device / "package", tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    objs: list[Path] = []
    compiled: list[tuple[Path, str]] = []

    def compile(src: Path, obj: Path):
        inc_flags = [x for i in includes for x in ("-I", str(i))]
        cmd = build_mod.compile_command(cxx_rec, src, obj, inc_flags, ["-Wno-error", "-Os"])
        cmd = ["--target=arm64e-apple-ios27.0" if str(v).startswith("--target=") else v for v in cmd]
        res = subprocess.run(cmd, cwd=cxx_rec["directory"], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        obj.with_suffix(".log").write_text(res.stdout)
        if res.returncode:
            raise SystemExit(f"Compile FAILED for {src.name}:\n" + res.stdout[-8000:])
        compiled.append((src, src.read_text()))

    bl_o = out / "Tb375fcBacklight.o"
    compile(pkg / "Tb375fcBacklight.cpp", bl_o)
    bl_late = out / "Tb375fcBacklight.late.o"
    gop_mod.defer_constructor(bl_o, bl_late, "__GLOBAL__sub_I_Tb375fcBacklight.cpp")
    objs.append(bl_late)

    probe_o = out / "Tb375fcBacklightProbe.o"
    compile(pkg / "Tb375fcBacklightProbe.cpp", probe_o)
    objs.append(probe_o)

    # tb375fc_mali_note_ui_activity() is a strong reference into libTb375fcMacosServices.a
    # (Tb375fcMaliDriver.cpp) and tb375fc_mali_note_display_power() is a plain weak one;
    # only weak_import declarations need generated hidden defaults.
    stub_text, stub_symbols, stub_skipped = gop_mod.weak_import_defaults(compiled)
    stub_source = out / "WeakDefaults.cpp"
    stub_source.write_text(stub_text)
    if stub_symbols:
        stub_obj = out / "WeakDefaults.o"
        inc_flags = [x for i in [*includes, out] for x in ("-I", str(i))]
        cmd = build_mod.compile_command(cxx_rec, stub_source, stub_obj, inc_flags, ["-Wno-error", "-Os"])
        cmd = ["--target=arm64e-apple-ios27.0" if str(v).startswith("--target=") else v for v in cmd]
        res = subprocess.run(cmd, cwd=cxx_rec["directory"], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        stub_obj.with_suffix(".log").write_text(res.stdout)
        if res.returncode:
            raise SystemExit("Compile FAILED for WeakDefaults.cpp:\n" + res.stdout[-8000:])
        objs.append(stub_obj)

    subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objs)], check=True)
    digest = sha(archive)
    (out / "build-report.json").write_text(json.dumps({
        "archive": str(archive),
        "archive_sha256": digest,
        "sources": [str(p.relative_to(device)) for p, _ in compiled],
        "weak_default_symbols": stub_symbols,
        "weak_default_skipped": stub_skipped,
    }, indent=2) + "\n")

    link_target = records / "mach.development.bcm2837.unstripped.noctf"
    stamp = records / ".tb375fc-backlight-link-input.json"
    stamp_text = json.dumps({"archive_sha256": digest}, indent=2) + "\n"
    prev = stamp.read_text() if stamp.is_file() else ""
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", dir=records, prefix=stamp.name + ".", delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f"TB375FC backlight archive changed: invalidated {link_target}")
    print(f"TB375FC backlight archive passed: {archive} ({digest[:12]})")


if __name__ == "__main__":
    main()
