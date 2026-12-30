#!/usr/bin/env python3
"""Build the TB375FC Bluetooth archive: build/tb375fc-bt/libTb375fcBt.a

Contains exactly one translation unit, the clean-room UART.SK host transport
package/bluetooth/Tb375fcBtTransportSk.c (docs/port-bt-cleanroom.md path B):

  - kern_control "com.apple.uart.sk.bluetooth" (privileged, SOCK_STREAM)
  - read-only sysctls kern.qbt_boot / kern.qbt_power_on / kern.qbt_firmware
  - H4 frame parser with a bounded controller-event replay buffer
  - host->controller byte queue drained by the Tb375fcBluetooth.cpp worker

The archive is force-loaded (CONFIG_XNU_EXTRA_LD_ARCHIVES) AFTER
libTb375fcWireless.a, whose Tb375fcBtTransportStub.c keeps weak hidden
definitions of the same qbt_transport contract symbols, so the strong Sk
definitions override the stub at link time (the same dedup pattern as the
vdec archive). Trees that drop this archive fall back to the stub unchanged.

Nothing here selects behaviour at build time: the Sk transport registers its
kctl/sysctls only when the tb375fc-bt-sk boot argument is set, and the driver
still needs tb375fc-bt=1|2 before it even starts the worker.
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
    c_rec = json.loads((records / "bsd/DEVELOPMENT/bsd_init.o.json").read_text().strip().rstrip(","))
    build_mod = load_helper("tb375fc_bt_compile", tree / "scripts/build-sheng-source-drivers.py")

    out = tree / "build/tb375fc-bt"
    out.mkdir(parents=True, exist_ok=True)
    archive = out / "libTb375fcBt.a"
    archive.unlink(missing_ok=True)

    xnu_inc = [tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern",
               tree / ".cache/xnu-work/bsd"]
    bt_inc = [device / "package/bluetooth", device / "package", *xnu_inc]

    src = device / "package/bluetooth/Tb375fcBtTransportSk.c"
    obj = out / "Tb375fcBtTransportSk.o"
    inc_flags = [x for i in bt_inc for x in ("-I", str(i))]
    cmd = build_mod.compile_command(c_rec, src, obj, inc_flags, ["-Wno-error", "-Os"])
    cmd = ["--target=arm64e-apple-ios27.0" if str(v).startswith("--target=") else v for v in cmd]
    res = subprocess.run(cmd, cwd=c_rec["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    obj.with_suffix(".log").write_text(res.stdout)
    if res.returncode:
        raise SystemExit(f"Compile FAILED for {src.name}:\n" + res.stdout[-8000:])

    # Contract sanity: the eight qbt_transport symbols must be external
    # definitions in this object so they can override the stub's weak hidden
    # fallbacks at kernel link time.
    syms = subprocess.run(["xcrun", "nm", "-gU", str(obj)],
                          text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if syms.returncode:
        raise SystemExit("nm FAILED on Tb375fcBtTransportSk.o:\n" + syms.stdout)
    contract = ["_qbt_transport_activity", "_qbt_transport_active", "_qbt_transport_boot_result",
                "_qbt_transport_init", "_qbt_transport_power_result", "_qbt_transport_receive",
                "_qbt_transport_tx_pending", "_qbt_transport_tx_take"]
    defined = set(line.split()[-1] for line in syms.stdout.splitlines() if line.strip())
    missing = [s for s in contract if s not in defined]
    if missing:
        raise SystemExit(f"Contract symbols missing from Tb375fcBtTransportSk.o: {missing}")

    subprocess.run(["xcrun", "ar", "rcs", str(archive), str(obj)], check=True)
    digest = sha(archive)

    link_target = records / "mach.development.bcm2837.unstripped.noctf"
    stamp = records / ".tb375fc-bt-link-input.json"
    stamp_text = json.dumps({"archive_sha256": digest}, indent=2) + "\n"
    prev = stamp.read_text() if stamp.is_file() else ""
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", dir=records, prefix=stamp.name + ".", delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f"TB375FC bt archive changed: invalidated {link_target}")
    print(f"TB375FC bt archive passed: {archive} ({digest[:12]}) "
          f"contract symbols: {', '.join(sorted(s.lstrip('_') for s in contract))}")


if __name__ == "__main__":
    main()
