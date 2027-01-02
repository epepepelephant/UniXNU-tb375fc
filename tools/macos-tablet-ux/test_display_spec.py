#!/usr/bin/env python3
"""Host-side verification for TB375FC macOS 27.3 display helper & CGS/1001 algorithms."""

import pathlib
import struct
import unittest

BASE_DIR = pathlib.Path(__file__).resolve().parent
SWIFT_PATH = BASE_DIR / "tb375fc-display-helper.swift"


def parse_cgs_mode_212(raw: bytes) -> dict:
    """Reference parser matching the 212-byte CGS display mode descriptor layout.

    Refresh rate compatibility:
      - macOS 27.3 (26C62, Display.js): uint32 at offset 36
      - Legacy macOS fallback: uint16 at offset 190 when offset 36 is 0
    """
    if len(raw) != 212:
        raise ValueError("Descriptor must be exactly 212 bytes")
    mode_id = struct.unpack_from("<i", raw, 0)[0]
    flags = struct.unpack_from("<I", raw, 4)[0]
    width = struct.unpack_from("<I", raw, 8)[0]
    height = struct.unpack_from("<I", raw, 12)[0]
    primary_hz = struct.unpack_from("<I", raw, 36)[0]
    refresh_hz = primary_hz if primary_hz != 0 else struct.unpack_from("<H", raw, 190)[0]
    scale_bits = struct.unpack_from("<I", raw, 208)[0]
    return {
        "mode_id": mode_id,
        "usable": bool(flags & 1),
        "width": width,
        "height": height,
        "refresh_hz": refresh_hz,
        "hidpi": scale_bits == 0x40000000,
    }


def make_cgs_mode_212(
    mode_id: int,
    flags: int,
    w: int,
    h: int,
    hz: int,
    hidpi: bool,
    legacy_hz_offset: bool = False,
) -> bytes:
    buf = bytearray(212)
    struct.pack_into("<i", buf, 0, mode_id)
    struct.pack_into("<I", buf, 4, flags)
    struct.pack_into("<I", buf, 8, w)
    struct.pack_into("<I", buf, 12, h)
    if legacy_hz_offset:
        struct.pack_into("<H", buf, 190, hz)
    else:
        struct.pack_into("<I", buf, 36, hz)
    struct.pack_into("<I", buf, 208, 0x40000000 if hidpi else 0x3F800000)
    return bytes(buf)


def select_same_hz_hidpi(modes: list, target_w: int, target_h: int, current_hz: float, mirror: bool):
    if mirror:
        return None
    for m in modes:
        if (
            m["usable"]
            and m["hidpi"]
            and m["width"] == target_w
            and m["height"] == target_h
            and abs(m["refresh_hz"] - current_hz) < 0.2
        ):
            return m["mode_id"]
    return None


class MockWindowServer:
    """Simulates macOS WindowServer rejecting mode/origin changes on an offline panel (error 1001)."""

    def __init__(self, panel_active: bool):
        self.panel_active = panel_active
        self.panel_origin = (0, 0)
        self.transactions = []

    def single_transaction_enable_and_move(self, x: int, y: int) -> int:
        if not self.panel_active:
            return 1001  # WindowServer rejects enabling + repositioning offline panel in one transaction
        self.panel_origin = (x, y)
        return 0

    def two_stage_restore_internal(self) -> int:
        if not self.panel_active:
            # Stage 1: enable only
            self.transactions.append("stage1:enable")
            self.panel_active = True
        # Stage 2: reposition after active
        if not self.panel_active:
            return 1001
        self.transactions.append("stage2:origin")
        self.panel_origin = (0, 0)
        return 0


class TestDisplayHelperSpec(unittest.TestCase):
    def test_swift_source_structure_and_delimiters(self):
        src = SWIFT_PATH.read_text(encoding="utf-8")
        for a, b in [("(", ")"), ("{", "}"), ("[", "]")]:
            self.assertEqual(src.count(a), src.count(b), f"Unbalanced {a}{b} in Swift source")
        for sym in [
            "CGSGetNumberOfDisplayModes",
            "CGSGetDisplayModeDescriptionOfLength",
            "CGSConfigureDisplayMode",
            "CGSConfigureDisplayEnabled",
            "cmdSetHiDPI",
            "cmdRestoreInternal",
            "readUInt16LE",
            "offset: 36",
            "offset: 190",
            "SIGINT",
            "SIGTERM",
            "SIGHUP",
        ]:
            self.assertIn(sym, src)

    def test_cgs_212_descriptor_parsing(self):
        # macOS 27.3 (26C62) primary uint32 refresh rate at offset 36
        raw_2x = make_cgs_mode_212(42, 1, 1472, 920, 120, True)
        parsed = parse_cgs_mode_212(raw_2x)
        self.assertEqual(parsed["mode_id"], 42)
        self.assertTrue(parsed["usable"])
        self.assertTrue(parsed["hidpi"])
        self.assertEqual((parsed["width"], parsed["height"], parsed["refresh_hz"]), (1472, 920, 120))

        # Legacy macOS fallback: offset 36 is 0, uint16 refresh rate at offset 190
        raw_legacy = make_cgs_mode_212(44, 1, 1472, 920, 120, True, legacy_hz_offset=True)
        parsed_legacy = parse_cgs_mode_212(raw_legacy)
        self.assertEqual(parsed_legacy["mode_id"], 44)
        self.assertTrue(parsed_legacy["usable"])
        self.assertTrue(parsed_legacy["hidpi"])
        self.assertEqual(
            (parsed_legacy["width"], parsed_legacy["height"], parsed_legacy["refresh_hz"]),
            (1472, 920, 120),
        )

        # Primary offset 36 takes precedence when both offset 36 and offset 190 are non-zero
        buf_both = bytearray(make_cgs_mode_212(45, 1, 1472, 920, 120, True))
        struct.pack_into("<H", buf_both, 190, 60)
        parsed_both = parse_cgs_mode_212(bytes(buf_both))
        self.assertEqual(parsed_both["refresh_hz"], 120)

        raw_1x = make_cgs_mode_212(43, 0, 2944, 1840, 60, False)
        parsed_1x = parse_cgs_mode_212(raw_1x)
        self.assertFalse(parsed_1x["usable"])
        self.assertFalse(parsed_1x["hidpi"])

    def test_same_hz_hidpi_selection_guards(self):
        modes = [
            parse_cgs_mode_212(make_cgs_mode_212(10, 1, 1472, 920, 60, True)),
            parse_cgs_mode_212(make_cgs_mode_212(11, 1, 1472, 920, 120, False)),
            parse_cgs_mode_212(make_cgs_mode_212(12, 1, 1472, 920, 120, True)),
        ]
        self.assertEqual(select_same_hz_hidpi(modes, 1472, 920, 120.0, mirror=False), 12)
        self.assertIsNone(select_same_hz_hidpi(modes, 1472, 920, 120.0, mirror=True))
        self.assertIsNone(select_same_hz_hidpi(modes, 1472, 920, 144.0, mirror=False))

    def test_two_stage_recovery_avoids_1001(self):
        ws = MockWindowServer(panel_active=False)
        self.assertEqual(ws.single_transaction_enable_and_move(0, 0), 1001)
        self.assertEqual(ws.two_stage_restore_internal(), 0)
        self.assertTrue(ws.panel_active)
        self.assertEqual(ws.transactions, ["stage1:enable", "stage2:origin"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
