#!/usr/bin/env python3
"""Automated Linux-host self-test suite for TB375FC macOS tablet UX tools."""

import json
import os
import signal
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
SCALE_SH = TOOL_DIR / "tb375fc-scale.sh"
FIRSTBOOT_SH = TOOL_DIR / "tb375fc-firstboot-check.sh"
STATUS_SH = TOOL_DIR / "tb375fc-status.sh"
ALL_SCRIPTS = [SCALE_SH, FIRSTBOOT_SH, STATUS_SH]


def parse_env_file(path: Path) -> dict[str, str]:
    data: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        data[k] = v.strip("'\"")
    return data


class TestTabletUxScripts(unittest.TestCase):
    def test_scripts_exist_executable_and_pass_bash_syntax(self) -> None:
        for script in ALL_SCRIPTS:
            with self.subTest(script=script.name):
                self.assertTrue(script.is_file(), f"Missing script: {script}")
                self.assertTrue(
                    os.access(script, os.X_OK),
                    f"Script is not executable: {script}",
                )
                res = subprocess.run(
                    ["bash", "-n", str(script)],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(
                    res.returncode,
                    0,
                    f"bash -n failed for {script.name}: {res.stderr}",
                )

    def test_scale_presets_confirm_and_keep(self) -> None:
        expected = {
            "2x": "1472x920",
            "2.25x": "1308x818",
            "2.5x": "1178x736",
        }
        for preset, expected_res in expected.items():
            with self.subTest(preset=preset), tempfile.TemporaryDirectory() as tmpdir:
                proc = subprocess.run(
                    [
                        str(SCALE_SH),
                        preset,
                        "--dry-run",
                        "--timeout",
                        "5",
                        "--state-dir",
                        tmpdir,
                    ],
                    input="y\n",
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
                self.assertIn(expected_res, proc.stdout)
                self.assertIn("已确认保留档位", proc.stdout)

                state = parse_env_file(Path(tmpdir) / "scale-state.env")
                self.assertEqual(state["MODE_LABEL"], preset)
                self.assertEqual(state["MODE_RES"], expected_res)
                self.assertEqual(state["MODE_SCALING"], "on")

    def test_scale_timeout_auto_rollback(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            # Keep stdin open without sending input so read -t 1 genuinely times out
            t0 = time.monotonic()
            proc = subprocess.Popen(
                [
                    str(SCALE_SH),
                    "2x",
                    "--dry-run",
                    "--timeout",
                    "1",
                    "--state-dir",
                    tmpdir,
                ],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                proc.wait(timeout=10)
                elapsed = time.monotonic() - t0
                assert proc.stdout is not None and proc.stderr is not None
                stdout = proc.stdout.read()
                stderr = proc.stderr.read()
            finally:
                for stream in (proc.stdin, proc.stdout, proc.stderr):
                    if stream is not None:
                        stream.close()
                if proc.poll() is None:
                    proc.kill()

            combined = stdout + stderr
            self.assertGreaterEqual(elapsed, 0.9, f"Expected ~1s timeout, got {elapsed:.2f}s")
            self.assertNotEqual(proc.returncode, 0, combined)
            self.assertIn("等待确认超时", combined)
            self.assertIn("触发自动回退", combined)
            self.assertIn("原显示模式已恢复", combined)

            state = parse_env_file(Path(tmpdir) / "scale-state.env")
            self.assertEqual(state["MODE_LABEL"], "native")
            self.assertEqual(state["MODE_RES"], "2944x1840")

    def test_scale_sigint_auto_rollback(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            proc = subprocess.Popen(
                [
                    str(SCALE_SH),
                    "2.5x",
                    "--dry-run",
                    "--timeout",
                    "10",
                    "--state-dir",
                    tmpdir,
                ],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                time.sleep(0.3)
                proc.send_signal(signal.SIGINT)
                stdout, stderr = proc.communicate(timeout=5)
            finally:
                if proc.poll() is None:
                    proc.kill()

            combined = stdout + stderr
            self.assertEqual(proc.returncode, 130, combined)
            self.assertIn("触发自动回退", combined)
            state = parse_env_file(Path(tmpdir) / "scale-state.env")
            self.assertEqual(state["MODE_LABEL"], "native")
            self.assertEqual(state["MODE_RES"], "2944x1840")

    def test_scale_illegal_preset_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            proc = subprocess.run(
                [
                    str(SCALE_SH),
                    "3x-invalid",
                    "--dry-run",
                    "--state-dir",
                    tmpdir,
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("非法缩放档位", proc.stderr)

    def test_scale_restore_path(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            # First switch to 2.25x and confirm
            switch_proc = subprocess.run(
                [
                    str(SCALE_SH),
                    "2.25x",
                    "--dry-run",
                    "--timeout",
                    "5",
                    "--state-dir",
                    tmpdir,
                ],
                input="yes\n",
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(switch_proc.returncode, 0, switch_proc.stdout + switch_proc.stderr)

            # Now run restore
            restore_proc = subprocess.run(
                [
                    str(SCALE_SH),
                    "restore",
                    "--dry-run",
                    "--state-dir",
                    tmpdir,
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(restore_proc.returncode, 0, restore_proc.stdout + restore_proc.stderr)
            self.assertIn("恢复完成", restore_proc.stdout)

            state = parse_env_file(Path(tmpdir) / "scale-state.env")
            self.assertEqual(state["MODE_LABEL"], "native")
            self.assertEqual(state["MODE_RES"], "2944x1840")

    def test_firstboot_check_non_interactive_dry_run(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            proc = subprocess.run(
                [
                    str(FIRSTBOOT_SH),
                    "--non-interactive",
                    "--dry-run",
                    "--state-dir",
                    tmpdir,
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            out = proc.stdout

            # Must include the mandatory anti-lockout warning
            self.assertIn("禁止关闭备用无障碍屏幕键盘", out)

            # Verify all 6 steps appear in exact order
            markers = [
                "步骤 1/6: 触控指针",
                "步骤 2/6: 软键盘弹出",
                "步骤 3/6: 中文输入",
                "步骤 4/6: 实际锁屏并触控解锁",
                "步骤 5/6: Wi-Fi 与 SSH 连通性",
                "步骤 6/6: 默认显示与登录项基线记录",
            ]
            last_pos = -1
            for marker in markers:
                pos = out.find(marker)
                self.assertNotEqual(pos, -1, f"Missing marker: {marker}")
                self.assertGreater(pos, last_pos, f"Out-of-order marker: {marker}")
                last_pos = pos

    def test_status_dry_run_text_and_json(self) -> None:
        text_proc = subprocess.run(
            [str(STATUS_SH), "--dry-run"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(text_proc.returncode, 0, text_proc.stdout + text_proc.stderr)
        self.assertIn("TB375FC", text_proc.stdout)
        self.assertIn("8192 MB", text_proc.stdout)
        self.assertIn("零写系统目录", text_proc.stdout)

        json_proc = subprocess.run(
            [str(STATUS_SH), "--dry-run", "--json"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(json_proc.returncode, 0, json_proc.stdout + json_proc.stderr)
        payload = json.loads(json_proc.stdout)
        self.assertTrue(payload["dry_run"])
        self.assertTrue(payload["read_only"])
        self.assertEqual(payload["memory"]["total_mb"], 8192)
        self.assertIn("TB375FC", payload["device"])
        self.assertIn("120Hz", payload["display"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
