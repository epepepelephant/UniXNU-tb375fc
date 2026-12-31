#!/usr/bin/env python3
"""Build TB375FC macOS 27.3 (26C5035r, arm64e) Wi-Fi / Bluetooth archive:

  - Tb375fcConnSys.cpp        MT6897 ConnSys soc7_0 power/EMI/DMA + root-only
                              IOUserClient, includes Tb375fcWifiEngine.h and
                              Tb375fcWifiCrypto.h (802.11 STA / WPA2 / AES-CCMP)
  - Tb375fcWifiEthBridge.cpp  en0 <-> Wi-Fi engine data plane (TX hook, ifnet RX,
                              link state) on top of package/macos-eth
  - Tb375fcBluetooth.cpp      BGFSYS power-on + BEIF H4 HCI ring + ADT/IOService
  - Tb375fcBtTransportStub.c  inert host transport (no APSL-2.0 / GPL-2.0 code)

Both drivers are inert unless the tb375fc-connsys / connsys and tb375fc-bt / bt
boot-args enable them, and Tb375fcConnSys.cpp's static constructor is deferred
(__mod_deferred) so the archive registers no metaclass at kernel start.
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


def compile_one(build_mod, rec, src: Path, obj: Path, includes: list[Path], extra: list[str] | None = None):
    extra = extra or []
    inc_flags = [x for i in includes for x in ("-I", str(i))]
    cmd = build_mod.compile_command(rec, src, obj, inc_flags, ["-Wno-error", "-Os", *extra])
    cmd = ["--target=arm64e-apple-ios27.0" if str(v).startswith("--target=") else v for v in cmd]
    res = subprocess.run(cmd, cwd=rec["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    obj.with_suffix(".log").write_text(res.stdout)
    if res.returncode:
        raise SystemExit(f"Compile FAILED for {src.name}:\n" + res.stdout[-8000:])


def main():
    device = Path(os.environ["UNIXNU_DEVICE"]).resolve()
    tree = Path.cwd().resolve()
    records = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    cxx_rec = json.loads((records / "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json").read_text().strip().rstrip(","))
    c_rec = json.loads((records / "bsd/DEVELOPMENT/bsd_init.o.json").read_text().strip().rstrip(","))
    build_mod = load_helper("tb375fc_wireless_compile", tree / "scripts/build-sheng-source-drivers.py")
    gop_mod = load_helper("tb375fc_gop_defer", device / "scripts/build-tb375fc-macos-gop.py")

    out = tree / "build/tb375fc-wireless"
    out.mkdir(parents=True, exist_ok=True)
    archive = out / "libTb375fcWireless.a"
    archive.unlink(missing_ok=True)

    xnu_inc = [tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern",
               tree / ".cache/xnu-work/bsd"]
    wifi_inc = [device / "package/wireless", device / "package", *xnu_inc]
    bt_inc = [device / "package/bluetooth", device / "package", *xnu_inc]

    objs: list[Path] = []
    compiled_sources: list[Path] = []

    def compile(src: Path, rec, obj: Path, includes: list[Path], extra: list[str] | None = None):
        compile_one(build_mod, rec, src, obj, includes, extra)
        compiled_sources.append(src)

    # 1. ConnSys + Wi-Fi engine (metaclass constructor deferred, registered on demand)
    cs_o = out / "Tb375fcConnSys.o"
    # DMA audit 2026-12-31: io_copy_to() must never take a WC memcpy shortcut again.
    # wimg_to_pte() downgrades VM_WIMG_WCOMB to Device-GRE for PAs outside
    # is_dram_addr()/pa_valid() (EMI 0x8CC00000, Wi-Fi DMA pool 0x8D900000), and
    # memcpy's unaligned overlapping-tail stp faults with ESR 0x96000061.
    cs_src = (device / "package/wireless/Tb375fcConnSys.cpp").read_text()
    if "memcpy(reinterpret_cast<void *>(dst_va)" in cs_src:
        raise SystemExit("Tb375fcConnSys.cpp io_copy_to() has the WC memcpy shortcut again (ESR 0x96000061 trap)")
    compile(device / "package/wireless/Tb375fcConnSys.cpp", cxx_rec, cs_o, wifi_inc)
    cs_late = out / "Tb375fcConnSys.late.o"
    gop_mod.defer_constructor(cs_o, cs_late, "__GLOBAL__sub_I_Tb375fcConnSys.cpp")
    objs.append(cs_late)

    # 2. en0 data-plane bridge
    br_o = out / "Tb375fcWifiEthBridge.o"
    compile(device / "package/wireless/Tb375fcWifiEthBridge.cpp", cxx_rec, br_o, wifi_inc)
    objs.append(br_o)

    # 3. Bluetooth (BGFSYS / BEIF H4) + inert host transport
    bt_o = out / "Tb375fcBluetooth.o"
    compile(device / "package/bluetooth/Tb375fcBluetooth.cpp", cxx_rec, bt_o, bt_inc)
    objs.append(bt_o)
    tr_o = out / "Tb375fcBtTransportStub.o"
    compile(device / "package/bluetooth/Tb375fcBtTransportStub.c", c_rec, tr_o, bt_inc)
    objs.append(tr_o)

    # Hidden weak defaults for the weak_import declarations of this archive's own
    # sources (tb375fc_spmi_lock/unlock, tb375fc_ethernet_set_link). Strong
    # definitions elsewhere in the kernel win; symbols already defined inside this
    # archive are skipped. Tb375fcWifiEngine.h is excluded from the generated TU:
    # it compiles only after Tb375fcConnSys.cpp declares g_cs/cs_r32 (it is
    # included at its line 1133, past them), and the generated TU only has to
    # type-check the weak_import declarations, which use none of its contents.
    stub_text, stub_symbols, stub_skipped = gop_mod.weak_import_defaults(
        [(path, path.read_text()) for path in compiled_sources],
        exclude_includes=("Tb375fcWifiEngine.h",))
    stub_source = out / "WeakDefaults.cpp"
    stub_source.write_text(stub_text)
    if stub_symbols:
        stub_obj = out / "WeakDefaults.o"
        stub_includes = [out, device / "package", device / "package/wireless",
                         device / "package/bluetooth", *xnu_inc]
        compile_one(build_mod, cxx_rec, stub_source, stub_obj, stub_includes)
        objs.append(stub_obj)
        print("TB375FC wireless weak defaults: " + ", ".join(sorted(stub_symbols)))
    if stub_skipped:
        print("TB375FC wireless weak defaults skipped (defined in archive): "
              + ", ".join(sorted(stub_skipped)))

    subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objs)], check=True)
    digest = sha(archive)

    link_target = records / "mach.development.bcm2837.unstripped.noctf"
    stamp = records / ".tb375fc-wireless-link-input.json"
    stamp_text = json.dumps({"archive_sha256": digest}, indent=2) + "\n"
    prev = stamp.read_text() if stamp.is_file() else ""
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", dir=records, prefix=stamp.name + ".", delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f"TB375FC wireless archive changed: invalidated {link_target}")
    print(f"TB375FC wireless archive passed: {archive} ({digest[:12]})")


if __name__ == "__main__":
    main()
