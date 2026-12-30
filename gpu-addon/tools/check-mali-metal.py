#!/usr/bin/env python3
"""Verify the vendored Mali-G615 Metal user-space sources under gpu-addon/.

Checks, in this order:

1. every file below gpu-addon/ is listed in SOURCES.sha256 (and nothing listed is
   missing);
2. each listed file has the recorded SHA-256 and byte count;
3. each listed file carries the recorded SPDX line, and that line is one of the
   licences this repository may redistribute;
4. no file contains a GPL, AGPL or APSL marker;
5. no file is binary (every vendored file must decode as UTF-8 and hold no NUL
   byte) and none is larger than 8 MiB.

`--host-checks` additionally compiles and runs the vendored NativeMetal contract
layout test and syntax-checks the csf-mali-v11 sources with the host compiler.
That step executes code copied from a third-party repository and is therefore
off by default.

Exit status is 0 only when every check passes.
"""
from __future__ import annotations

import argparse
import hashlib
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ADDON = HERE.parent
MANIFEST = ADDON / "SOURCES.sha256"
# Files that describe the vendored tree instead of being part of it.
META = {"SOURCES.sha256", "NOTICE.additions.md", "LICENSE-MIT.txt", "README.md"}
ALLOWED_SPDX = {"MIT", "BSD-2-Clause-Patent"}
ALLOWED_ORIGIN = {"native-metal-derived", "liimagination-original", "mesa-third-party"}
FORBIDDEN_MARKERS = (b"GPL", b"AGPL", b"APSL")
MAX_BYTES = 8 * 1024 * 1024
SPDX_RE = re.compile(rb"SPDX-License-Identifier:\s*([A-Za-z0-9.\-+]+)")


def read_manifest():
    entries = []
    for number, line in enumerate(MANIFEST.read_text().splitlines(), 1):
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) != 8:
            raise SystemExit(f"{MANIFEST}:{number}: expected 8 tab-separated fields, got {len(fields)}")
        path, digest, size, spdx, origin, upstream, counterpart, overlap = fields
        entries.append(dict(path=path, sha256=digest, bytes=int(size), spdx=spdx, origin=origin,
                            upstream=upstream, counterpart=counterpart, overlap=overlap))
    return entries


def check_tree(entries):
    problems = []
    listed = {entry["path"] for entry in entries}
    present = {str(path.relative_to(ADDON)) for path in ADDON.rglob("*")
               if path.is_file() and not str(path.relative_to(ADDON)).startswith("tools/")
               and str(path.relative_to(ADDON)) not in META}
    for path in sorted(present - listed):
        problems.append(f"unlisted file: {path}")
    for path in sorted(listed - present):
        problems.append(f"listed file is missing: {path}")
    for entry in entries:
        path = ADDON / entry["path"]
        if not path.is_file():
            continue
        data = path.read_bytes()
        if len(data) != entry["bytes"]:
            problems.append(f"{entry['path']}: {len(data)} bytes, manifest says {entry['bytes']}")
        digest = hashlib.sha256(data).hexdigest()
        if digest != entry["sha256"]:
            problems.append(f"{entry['path']}: sha256 {digest}, manifest says {entry['sha256']}")
        match = SPDX_RE.search(data[:400])
        found = match.group(1).decode() if match else "NONE"
        if found != entry["spdx"]:
            problems.append(f"{entry['path']}: SPDX {found}, manifest says {entry['spdx']}")
        if found not in ALLOWED_SPDX:
            problems.append(f"{entry['path']}: licence {found} is not redistributable here")
        if entry["origin"] not in ALLOWED_ORIGIN:
            problems.append(f"{entry['path']}: unknown origin {entry['origin']}")
        if entry["origin"] == "native-metal-derived" and entry["counterpart"] == "-":
            problems.append(f"{entry['path']}: native-metal-derived without a counterpart")
        for marker in FORBIDDEN_MARKERS:
            if marker in data:
                problems.append(f"{entry['path']}: contains a {marker.decode()} marker")
        if len(data) > MAX_BYTES:
            problems.append(f"{entry['path']}: {len(data)} bytes exceeds the {MAX_BYTES} byte limit")
        if b"\x00" in data:
            problems.append(f"{entry['path']}: contains NUL bytes (binary content is not vendored)")
        else:
            try:
                data.decode("utf-8")
            except UnicodeDecodeError:
                problems.append(f"{entry['path']}: is not valid UTF-8")
    return problems


def host_checks():
    """Compile and run the vendored contract layout test; syntax-check csf-mali-v11."""
    problems = []
    compiler = subprocess.run(["sh", "-c", "command -v c++ || command -v g++ || command -v clang++"],
                              capture_output=True, text=True).stdout.strip()
    if not compiler:
        return ["no host C++ compiler for --host-checks"]
    with tempfile.TemporaryDirectory(prefix="mali-metal-host-") as scratch:
        binary = Path(scratch) / "schema_layout_test"
        build = [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", f"-I{ADDON / 'schema/include'}",
                 str(ADDON / "schema/tests/schema_layout_test.cpp"), "-o", str(binary)]
        result = subprocess.run(build, capture_output=True, text=True)
        if result.returncode:
            problems.append("schema layout test does not compile:\n" + result.stderr.strip())
        else:
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            if run.returncode:
                problems.append("schema layout test fails:\n" + (run.stdout + run.stderr).strip())
        cc = subprocess.run(["sh", "-c", "command -v cc || command -v gcc || command -v clang"],
                            capture_output=True, text=True).stdout.strip()
        if not cc:
            problems.append("no host C compiler for the csf-mali-v11 syntax check")
        else:
            for source in sorted((ADDON / "csf-mali-v11/src").glob("*.c")):
                command = [cc, "-fsyntax-only", "-std=gnu11", "-DPAN_ARCH=11",
                           f"-I{ADDON / 'csf-mali-v11/include'}", f"-I{ADDON / 'csf-mali-v11/src'}",
                           f"-I{ADDON / 'air-to-valhall/include'}", f"-I{ADDON / 'schema/include'}",
                           str(source)]
                result = subprocess.run(command, capture_output=True, text=True)
                if result.returncode:
                    problems.append(f"{source.name}: syntax check failed:\n" + result.stderr.strip()[:2000])
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host-checks", action="store_true",
                        help="also compile and run the vendored contract test and syntax-check csf-mali-v11")
    arguments = parser.parse_args()
    entries = read_manifest()
    problems = check_tree(entries)
    total = sum(entry["bytes"] for entry in entries)
    origins = {}
    for entry in entries:
        origins[entry["origin"]] = origins.get(entry["origin"], 0) + 1
    print(f"gpu-addon: {len(entries)} files, {total} bytes, origins {origins}")
    if arguments.host_checks:
        problems += host_checks()
    for problem in problems:
        print("FAIL " + problem, file=sys.stderr)
    if problems:
        print(f"gpu-addon: {len(problems)} problem(s)", file=sys.stderr)
        return 1
    print("gpu-addon: manifest, licences and content checks passed"
          + (" (including host checks)" if arguments.host_checks else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
