#!/usr/bin/env python3
"""Build the TB375FC macOS 27.3 (26C5035r, arm64e) key HID archive.

Source (package/keys-hid):
  - Tb375fcKeysHid.cpp  IOHIDDevice published with a runtime-adopted vtable (Consumer
                        Control: Power / Volume Increment / Volume Decrement) that turns
                        tb375fc_keys_hid_report(mask) into input reports through the
                        original IOHIDDevice::handleReport. It polls nothing: the key
                        poller stays in package/power-m9 (branch port/audio-power-usb).
  - Tb375fcKeysHid.h    mask ABI shared with that poller.

Output: build/tb375fc-keys/libTb375fcKeys.a

Everything is gated on the key poller's own boot-arg keys=1 (default 0 = inert: no
thread, no metaclass, no device). The adopted vtable table comes from
package/touch-m4/Tb375fcHidSlots26C5035r.h (26C5035r prelinked IOHIDDevice, 334 slots),
so the include path carries package/touch-m4. The file has no static constructor to
defer: the only constructor is the STARTUP(EARLY_BOOT) registration, which must run.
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
    build_mod = load_helper("tb375fc_keys_compile", tree / "scripts/build-sheng-source-drivers.py")
    gop_mod = load_helper("tb375fc_keys_gop", device / "scripts/build-tb375fc-macos-gop.py")

    out = tree / "build/tb375fc-keys"
    out.mkdir(parents=True, exist_ok=True)
    archive = out / "libTb375fcKeys.a"
    archive.unlink(missing_ok=True)

    pkg = device / "package/keys-hid"
    includes = [pkg, device / "package/touch-m4", device / "package",
                tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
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

    src = pkg / "Tb375fcKeysHid.cpp"
    obj = out / "Tb375fcKeysHid.o"
    compile(src, obj)
    objs.append(obj)

    # No weak_import declaration today; keep the generated hidden defaults for future ones.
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
    stamp = records / ".tb375fc-keys-link-input.json"
    stamp_text = json.dumps({"archive_sha256": digest}, indent=2) + "\n"
    prev = stamp.read_text() if stamp.is_file() else ""
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", dir=records, prefix=stamp.name + ".", delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f"TB375FC keys archive changed: invalidated {link_target}")
    print(f"TB375FC keys archive passed: {archive} ({digest[:12]})")


if __name__ == "__main__":
    main()
