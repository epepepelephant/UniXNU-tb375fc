#!/usr/bin/env python3
"""Build the TB375FC macOS 27.3 (26C5035r, arm64e) audio archive.

Sources (package/audio-m9):
  - Tb375fcAudio.cpp          MT6897 AFE + APLL2 + ETDM_OUT4 + DL2 SRAM ring + 4x AW883xx
                              (MIT, imported from liimagination/UniXNU-tb375fc@f9488f9)
  - ShengAudioService.cpp     ShengAudio / ShengAudioUserClient IOService
                              (BSD-2-Clause-Patent, same origin)
  - Tb375fcAudioProbeGlue.cpp preModLoad/postModLoad class registration (MIT, same origin)
  - Tb375fcAudioBootstrap.cpp STARTUP worker that calls tb375fc_audio_probe() (ours)

Output: build/tb375fc-audio/libTb375fcAudio.a

Everything is gated on the `audio=N` boot-arg (default off): without it the bootstrap
does not start a thread and tb375fc_audio_probe() returns before touching the SPM audio
domain, APLL2, ETDM_OUT4, the four amplifiers or the user client.

The user-space CoreAudio HAL plug-in is a separate, host-side artifact:
scripts/build-tb375fc-audio-hal.py builds package/audio-m9/hal into
Tb375fcAudio.driver for /Library/Audio/Plug-Ins/HAL on the Data volume.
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
    build_mod = load_helper("tb375fc_audio_compile", tree / "scripts/build-sheng-source-drivers.py")
    gop_mod = load_helper("tb375fc_audio_gop", device / "scripts/build-tb375fc-macos-gop.py")

    out = tree / "build/tb375fc-audio"
    out.mkdir(parents=True, exist_ok=True)
    archive = out / "libTb375fcAudio.a"
    archive.unlink(missing_ok=True)

    pkg = device / "package/audio-m9"
    xnu_inc = [tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    includes = [pkg, pkg / "ref", *xnu_inc]

    objs: list[Path] = []
    compiled: list[tuple[Path, str]] = []

    def compile(src: Path, obj: Path, extra: list[str] | None = None):
        inc_flags = [x for i in includes for x in ("-I", str(i))]
        cmd = build_mod.compile_command(cxx_rec, src, obj, inc_flags, ["-Wno-error", "-Os", *(extra or [])])
        cmd = ["--target=arm64e-apple-ios27.0" if str(v).startswith("--target=") else v for v in cmd]
        res = subprocess.run(cmd, cwd=cxx_rec["directory"], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        obj.with_suffix(".log").write_text(res.stdout)
        if res.returncode:
            raise SystemExit(f"Compile FAILED for {src.name}:\n" + res.stdout[-8000:])
        compiled.append((src, src.read_text()))

    # 1. ShengAudio service: the metaclass constructor must not run at load time, so the
    #    __mod_init_func section is renamed and its initializer made external, exactly as
    #    Tb375fcAudioProbeGlue.cpp expects (it calls it between preModLoad and postModLoad).
    svc_o = out / "ShengAudioService.o"
    compile(pkg / "ShengAudioService.cpp", svc_o)
    svc_late = out / "ShengAudioService.late.o"
    gop_mod.defer_constructor(svc_o, svc_late, "__GLOBAL__sub_I_ShengAudioService.cpp")
    objs.append(svc_late)

    # 2. MT6897 AFE / ETDM / AW883xx driver.
    aud_o = out / "Tb375fcAudio.o"
    compile(pkg / "Tb375fcAudio.cpp", aud_o)
    objs.append(aud_o)

    # 3. Class registration glue and the boot-arg gated bootstrap.
    for name in ("Tb375fcAudioProbeGlue.cpp", "Tb375fcAudioBootstrap.cpp"):
        co = out / (Path(name).stem + ".o")
        compile(pkg / name, co)
        objs.append(co)

    # 4. Hidden weak defaults for the weak_import declarations of the compiled sources
    #    (Tb375fcAudio.cpp weak-imports gTb375fcDisplayOff); arm64e cannot link an
    #    undefined weak import.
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
    stamp = records / ".tb375fc-audio-link-input.json"
    stamp_text = json.dumps({"archive_sha256": digest}, indent=2) + "\n"
    prev = stamp.read_text() if stamp.is_file() else ""
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", dir=records, prefix=stamp.name + ".", delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f"TB375FC audio archive changed: invalidated {link_target}")
    print(f"TB375FC audio archive passed: {archive} ({digest[:12]})")


if __name__ == "__main__":
    main()
