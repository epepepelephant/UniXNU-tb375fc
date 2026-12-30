#!/usr/bin/env python3
"""Build the TB375FC CoreAudio HAL plug-in bundle (host side, needs macOS + Xcode).

Usage:
  python3 scripts/build-tb375fc-audio-hal.py <outdir> [target] [--transport TYPE]

  <outdir>     directory that receives Tb375fcAudio.driver (the framework's
               payload.runtime audio_tool interface passes the staging directory and
               the audio target as two positional arguments)
  target       clang target triple, default arm64e-apple-macos27.0
  --transport  built-in (default) | thunderbolt | virtual

The bundle is the user-space half of the audio port: it opens the kernel service
"ShengAudio" (package/audio-m9), maps the control page and the two sample rings and
runs the CoreAudio IO cycles. Install it as

  /Library/Audio/Plug-Ins/HAL/Tb375fcAudio.driver

on the macOS Data volume and restart coreaudiod. The kernel half stays off until the
`audio=1` boot-arg is set; without it the plug-in loads and reports "service not
connected" (the Tb375fcAudio os_log line).

This script is intentionally independent of the framework's GPU-addon staging: the
board sets [payload.runtime] gpu_addon = false, and scripts/build-boot-runtime.py only
runs an audio_tool while it is assembling that addon.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parent
SRC = DEVICE / "package/audio-m9/hal/ShengAudioPlugIn.c"
REF = DEVICE / "package/audio-m9/ref"
PLIST = DEVICE / "package/audio-m9/hal/Info.plist"
BUNDLE = "Tb375fcAudio.driver"
EXECUTABLE = "ShengAudio"

TRANSPORTS = {
    "built-in": "kAudioDeviceTransportTypeBuiltIn",
    "thunderbolt": "kAudioDeviceTransportTypeThunderbolt",
    "virtual": "kAudioDeviceTransportTypeVirtual",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("outdir", type=Path)
    parser.add_argument("target", nargs="?", default="arm64e-apple-macos27.0")
    parser.add_argument("--transport", choices=sorted(TRANSPORTS), default="built-in")
    parser.add_argument("--no-codesign", action="store_true",
                        help="skip the ad-hoc signature (the bundle must still be signed "
                             "before coreaudiod loads it)")
    args = parser.parse_args()

    if sys.platform != "darwin":
        raise SystemExit("The CoreAudio HAL plug-in can only be built on macOS "
                         "(needs the macOS SDK and codesign).")

    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    outdir = args.outdir.resolve()
    bundle = outdir / BUNDLE
    shutil.rmtree(bundle, ignore_errors=True)
    bundle.mkdir(parents=True)

    command = [
        "xcrun", "clang",
        "-target", args.target,
        "-isysroot", sdk,
        "-I", str(REF),
        "-O2", "-g0",
        "-Wall", "-Wextra",
        "-bundle", "-fvisibility=hidden",
        f"-DTB375FC_AUDIO_TRANSPORT={TRANSPORTS[args.transport]}",
        "-framework", "CoreFoundation",
        "-framework", "IOKit",
        str(SRC),
        "-o", str(bundle / EXECUTABLE),
    ]
    subprocess.run(command, check=True)
    shutil.copy(PLIST, bundle / "Info.plist")

    cdhash = None
    if not args.no_codesign:
        subprocess.run(["codesign", "--force", "--sign", "-", "--pagesize", "4096",
                        "--identifier", "org.unixnu.tb375fc.audio", str(bundle)], check=True)
        subprocess.run(["codesign", "--verify", "--strict", str(bundle)], check=True)
        detail = subprocess.run(["codesign", "--display", "--verbose=4", str(bundle)],
                                capture_output=True, text=True, check=True).stderr
        match = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
        cdhash = match.group(1) if match else None

    report = {
        "bundle": str(bundle),
        "executable": EXECUTABLE,
        "target": args.target,
        "transport": args.transport,
        "cdhash": cdhash,
        "install_path": "/Library/Audio/Plug-Ins/HAL/" + BUNDLE,
    }
    (outdir / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    size = (bundle / EXECUTABLE).stat().st_size
    print(f"PASS: built {bundle} ({size:,} B, transport={args.transport}, cdhash={cdhash})")


if __name__ == "__main__":
    main()
