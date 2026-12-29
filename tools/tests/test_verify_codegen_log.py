"""Unit tests for tools/verify-codegen-log.py and config/accepted-codegen-warnings.json."""

from __future__ import annotations

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MODULE_PATH = ROOT / "tools" / "verify-codegen-log.py"
ALLOWLIST_PATH = ROOT / "config" / "accepted-codegen-warnings.json"

SPEC = importlib.util.spec_from_file_location("verify_codegen_log", MODULE_PATH)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class VerifyCodegenLogTests(unittest.TestCase):
    def test_checked_in_allowlist_schema(self) -> None:
        config = json.loads(ALLOWLIST_PATH.read_text(encoding="utf-8"))
        self.assertEqual(config["schema_version"], 1)
        ids = [entry["id"] for entry in config["warnings"]]
        self.assertIn("bdz-outside-function-82C5C560", ids)
        self.assertIn("bdz-outside-function-82C5C564", ids)

    def test_accepts_expected_fh2_warnings(self) -> None:
        log_text = "\n".join([
            "[2026-12-25 03:34:00.361] [warning] [core] [t35716] XEX patch signature hash mismatch",
            "[2026-12-25 03:46:17.749] [warning] [codegen] [t35716] bdz at 82C5C560 branches outside function to 82C5C794",
            "[2026-12-25 03:46:17.749] [warning] [codegen] [t35716] bdz at 82C5C564 branches outside function to 82C5C794",
            "[2026-12-25 03:46:24.000] [info] [core] [t35716] Codegen summary: 0 written",
        ]) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / "codegen.log"
            log_path.write_text(log_text, encoding="utf-8")
            result = MODULE.verify(log_path, ALLOWLIST_PATH)
            self.assertEqual(result["schema"], "lavender-shift.codegen-warning-verification.v1")
            self.assertEqual(result["warning_count"], 2)
            self.assertEqual(result["accepted"]["bdz-outside-function-82C5C560"], 1)
            self.assertEqual(result["accepted"]["bdz-outside-function-82C5C564"], 1)

    def test_negative_control_rejects_unrecognized_warning(self) -> None:
        log_text = "\n".join([
            "[2026-12-25 03:46:17.749] [warning] [codegen] [t1] bdz at 82C5C560 branches outside function to 82C5C794",
            "[2026-12-25 03:46:17.749] [warning] [codegen] [t1] bdz at 82C5C564 branches outside function to 82C5C794",
            "[2026-12-25 03:46:18.000] [warning] [codegen] [t1] unexpected new warning at 82001234",
        ]) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / "codegen.log"
            log_path.write_text(log_text, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "unrecognized warnings"):
                MODULE.verify(log_path, ALLOWLIST_PATH)

    def test_negative_control_rejects_missing_expected_warning(self) -> None:
        log_text = (
            "[2026-12-25 03:46:17.749] [warning] [codegen] [t1] "
            "bdz at 82C5C560 branches outside function to 82C5C794\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / "codegen.log"
            log_path.write_text(log_text, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "expected warnings not observed"):
                MODULE.verify(log_path, ALLOWLIST_PATH)

    def test_negative_control_rejects_ambiguous_allowlist(self) -> None:
        allowlist = {
            "schema_version": 1,
            "warnings": [
                {"id": "rule-a", "pattern": "^bdz at .*$", "reason": "r1"},
                {"id": "rule-b", "pattern": "^bdz at 82C5C560 .*$", "reason": "r2"},
            ],
        }
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            allow_path = tmp_path / "allow.json"
            allow_path.write_text(json.dumps(allowlist), encoding="utf-8")
            log_path = tmp_path / "codegen.log"
            log_path.write_text(
                "[warning] [codegen] bdz at 82C5C560 branches outside function to 82C5C794\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "ambiguous allowlist match"):
                MODULE.verify(log_path, allow_path)


if __name__ == "__main__":
    unittest.main()
