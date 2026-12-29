"""Unit tests for tools/check-findings.py and docs/findings/*.toml."""

from __future__ import annotations

import importlib.util
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MODULE_PATH = ROOT / "tools" / "check-findings.py"
FINDINGS_DIR = ROOT / "docs" / "findings"

SPEC = importlib.util.spec_from_file_location("check_findings", MODULE_PATH)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class CheckFindingsTests(unittest.TestCase):
    def test_repo_findings_are_valid(self) -> None:
        errors, file_count, finding_count = MODULE.validate_findings_dir(FINDINGS_DIR)
        self.assertEqual(errors, [])
        self.assertGreaterEqual(file_count, 3)
        self.assertGreaterEqual(finding_count, 60)

    def test_negative_control_missing_required_and_bad_confidence(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "sample.toml"
            p.write_text(
                '[[finding]]\n'
                'group = "Audio"\n'
                'name = "broken entry"\n'
                'what = "missing how and source"\n'
                'confidence = "definitely"\n',
                encoding="utf-8",
            )
            errors, _, _ = MODULE.validate_findings_dir(Path(tmp))
            joined = "\n".join(errors)
            self.assertIn("missing or empty required string field 'how'", joined)
            self.assertIn("missing or empty required string field 'source'", joined)
            self.assertIn("invalid confidence 'definitely'", joined)

    def test_negative_control_malformed_hex_and_sub_address(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "hex.toml"
            p.write_text(
                '[[finding]]\n'
                'group = "Rendering"\n'
                'name = "bad hex test"\n'
                'v2 = "0X82474E2C and sub_8247ZZZ"\n'
                'what = "test"\n'
                'how = "test"\n'
                'confidence = "confirmed"\n'
                'source = "tests"\n',
                encoding="utf-8",
            )
            errors, _, _ = MODULE.validate_findings_dir(Path(tmp))
            joined = "\n".join(errors)
            self.assertIn("malformed hex literal '0X82474E2C'", joined)
            self.assertIn("malformed sub_ address 'sub_8247ZZZ'", joined)

    def test_negative_control_duplicate_finding_and_unknown_key(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "dups.toml"
            p.write_text(
                '[[finding]]\n'
                'group = "Audio"\n'
                'name = "same finding"\n'
                'what = "first"\n'
                'how = "xref"\n'
                'confidence = "confirmed"\n'
                'source = "src/a.cpp"\n'
                'bogus_key = "nope"\n\n'
                '[[finding]]\n'
                'group = "Audio"\n'
                'name = "same finding"\n'
                'what = "second"\n'
                'how = "xref"\n'
                'confidence = "probable"\n'
                'source = "src/b.cpp"\n',
                encoding="utf-8",
            )
            errors, _, _ = MODULE.validate_findings_dir(Path(tmp))
            joined = "\n".join(errors)
            self.assertIn("unknown keys ['bogus_key']", joined)
            self.assertIn("duplicate id/slug 'same-finding'", joined)
            self.assertIn("duplicate (group, name)", joined)


if __name__ == "__main__":
    unittest.main()
