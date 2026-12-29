"""Unit tests for tools/generate-fh2-symbols.py and src/mod/fh2_symbols.inc."""

from __future__ import annotations

import importlib.util
import re
import tempfile
import tomllib
import unittest
from pathlib import Path

MODULE_PATH = Path(__file__).resolve().parents[1] / "generate-fh2-symbols.py"
SPEC = importlib.util.spec_from_file_location("generate_fh2_symbols", MODULE_PATH)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class GenerateFh2SymbolsTests(unittest.TestCase):
    def test_checked_in_table_matches_sources(self) -> None:
        self.assertTrue(MODULE.OUTPUT.is_file(), "src/mod/fh2_symbols.inc must exist")
        self.assertEqual(MODULE.OUTPUT.read_text(encoding="utf-8"), MODULE.generate())

    def test_check_mode_succeeds_for_current_table(self) -> None:
        self.assertEqual(MODULE.main(["--check"]), 0)

    def test_every_hook_site_is_emitted(self) -> None:
        text = MODULE.generate()
        hooks = tomllib.loads(MODULE.HOOKS.read_text(encoding="utf-8")).get("midasm_hook", [])
        self.assertGreater(len(hooks), 0)
        for hook in hooks:
            addr_hex = f"0x{int(hook['address']):08X}"
            self.assertIn(addr_hex, text)
            pattern = rf'LAVENDER_SYMBOL\("hook\.{re.escape(hook["name"])}(?:\.\d+)?", {addr_hex}\)'
            self.assertRegex(text, pattern)

    def test_list_valued_symbols_are_expanded_and_sorted(self) -> None:
        text = MODULE.generate()
        self.assertIn('LAVENDER_SYMBOL("post.dof_decisions.0", 0x8246AC34)', text)
        self.assertIn('LAVENDER_SYMBOL("post.dof_decisions.1", 0x82467C0C)', text)
        self.assertIn('LAVENDER_SYMBOL("post.dof_decisions.2", 0x82467C3C)', text)

        sym_names = re.findall(r'^LAVENDER_SYMBOL\("([^"]+)", 0x[0-9A-F]{8}\)$', text, re.MULTILINE)
        self.assertEqual(sym_names, sorted(sym_names))
        off_names = re.findall(r'^LAVENDER_OFFSET\("([^"]+)", -?\d+\)$', text, re.MULTILINE)
        self.assertEqual(off_names, sorted(off_names))

    def test_check_mode_fails_when_output_is_stale(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            stale = Path(tmp) / "fh2_symbols.inc"
            stale.write_text("// stale\n", encoding="utf-8")
            rc = MODULE.main(["--check", "--output", str(stale)])
            self.assertEqual(rc, 1)

    def test_negative_control_rejects_bad_sha256_and_conflicting_symbol(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            hooks_file = tmp_path / "hooks.toml"
            hooks_file.write_text(
                '[[midasm_hook]]\naddress = 0x82000010\nname = "SampleHook"\n',
                encoding="utf-8",
            )

            bad_sha = tmp_path / "bad_sha.toml"
            bad_sha.write_text(
                'executable = "default.xex"\nsha256 = "not-hex"\n[symbols]\n[offsets]\n',
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                MODULE.generate(bad_sha, hooks_file)

            conflict = tmp_path / "conflict.toml"
            conflict.write_text(
                'executable = "default.xex"\n'
                'sha256 = "A9DEA6F1D1200AF8"\n'
                '[symbols]\n'
                '"hook.SampleHook" = 0x82000020\n'
                '[offsets]\n',
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                MODULE.generate(conflict, hooks_file)


if __name__ == "__main__":
    unittest.main()
