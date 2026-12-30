#!/usr/bin/env python3
"""Build the TB375FC macOS 27.3 (26C5035r, arm64e) VDEC archive.

Source (package/mali-m5):
  - Tb375fcVdec.cpp  MT6897 hardware video decode (VDEC M1/M2): VCP RV55 bring-up over
                     TinySys mailbox, capability query, multi-session decode and the
                     IOUserClient API dispatched by Tb375fcMaliUserClient selectors
                     20..25 (see Tb375fcVdecAbi.h). MIT (per-file SPDX), imported
                     unchanged except for the default-off gate in
                     tb375fc_vdec_init_async() (see NOTICE.additions.md).

Output: build/tb375fc-vdec/libTb375fcVdec.a

Why this archive exists: package/mali-m5/Tb375fcMaliDriver.cpp (force-loaded from
libTb375fcMacosServices.a) already calls tb375fc_vdec_init_async() and dispatches
selectors 20..25 into tb375fc_vdec_query/open/decode/poll/reset/close/close_owner, but
no archive compiled Tb375fcVdec.cpp, so those symbols were undefined at kernel link.
This archive only supplies them; nothing runs without boot-arg vdec=1 (M1) or vdec=2
(M1 + the 128x128 H.264 M2 self-test), and with the driver off the tables stay NULL so
every selector returns an error.

No vendor firmware is embedded: the driver maps the VCP firmware DRAM window that the
bootloader already reserved (MT6897_VCP_FW_DRAM_PHYS) and never loads a blob.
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
    build_mod = load_helper("tb375fc_vdec_compile", tree / "scripts/build-sheng-source-drivers.py")
    gop_mod = load_helper("tb375fc_vdec_gop", device / "scripts/build-tb375fc-macos-gop.py")

    out = tree / "build/tb375fc-vdec"
    out.mkdir(parents=True, exist_ok=True)
    archive = out / "libTb375fcVdec.a"
    archive.unlink(missing_ok=True)

    pkg = device / "package/mali-m5"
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

    # Tb375fcVdec.cpp has no static constructor and no late class registration: every
    # entry point is an extern "C" function called by the Mali driver, so the object is
    # archived as-is (as in the iPadOS kit build).
    src = pkg / "Tb375fcVdec.cpp"
    obj = out / "Tb375fcVdec.o"
    compile(src, obj)
    objs.append(obj)

    # tb375fc_mali_note_vdec_activity() is declared __attribute__((weak)) (not weak_import)
    # and defined by Tb375fcMaliDriver.cpp in libTb375fcMacosServices.a, so nothing has to
    # be generated for it. weak_import declarations (none today) would get hidden defaults.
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
    stamp = records / ".tb375fc-vdec-link-input.json"
    stamp_text = json.dumps({"archive_sha256": digest}, indent=2) + "\n"
    prev = stamp.read_text() if stamp.is_file() else ""
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", dir=records, prefix=stamp.name + ".", delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f"TB375FC vdec archive changed: invalidated {link_target}")
    print(f"TB375FC vdec archive passed: {archive} ({digest[:12]})")


if __name__ == "__main__":
    main()
