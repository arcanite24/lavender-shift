#!/usr/bin/env python3
"""Unit tests for the Lavender Shift cross-platform CLI (tools/lavender*.py)."""

from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
import zipfile
import zlib
from pathlib import Path
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import lavender  # noqa: E402
import lavender_common as common  # noqa: E402
import lavender_config as config  # noqa: E402
import lavender_deck as deck  # noqa: E402
import lavender_dlc as dlc  # noqa: E402
import lavender_hardware as hardware  # noqa: E402
import lavender_mods as mods  # noqa: E402
import lavender_radio as radio  # noqa: E402
import lavender_saves as saves  # noqa: E402
import lavender_shaders as shaders  # noqa: E402
import lavender_steam as steam  # noqa: E402


def _run_cli(argv: list[str]) -> tuple[int, str, str]:
    stdout, stderr = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
        try:
            code = lavender.main(argv)
        except SystemExit as exc:
            code = 0 if exc.code is None else (int(exc.code) if isinstance(exc.code, int) else 1)
    return code, stdout.getvalue(), stderr.getvalue()


def _make_png(width: int = 2, height: int = 2) -> bytes:
    """Builds a minimal valid 8-bit RGBA non-interlaced PNG."""
    def chunk(kind: bytes, body: bytes) -> bytes:
        crc = zlib.crc32(kind + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    raw = b"".join(b"\x00" + (b"\xff\x80\x40\xff" * width) for _ in range(height))
    idat = zlib.compress(raw)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def _make_stfs(title_id: int, display_name: str, files: dict[str, bytes]) -> bytes:
    """Builds a minimal valid single-table contiguous STFS LIVE package."""
    header_size = 0xA000
    block_size = 0x1000
    data = bytearray(header_size)
    data[0:4] = b"LIVE"
    struct.pack_into(">I", data, 0x340, header_size)
    struct.pack_into(">I", data, 0x344, 0x00000002)  # Marketplace content
    struct.pack_into(">4I", data, 0x354, 0x7C7779D1, 0, 0, title_id)
    # Volume descriptor at 0x379: flags bit0=1 -> 1 hash table block per 170 data blocks,
    # table_blocks = 1 (at 0x379+3), table_start = 0 (at 0x379+5..8).
    data[0x379 + 2] = 0x01
    struct.pack_into("<H", data, 0x379 + 3, 1)
    data[0x379 + 5:0x379 + 8] = (0).to_bytes(3, "little")
    encoded_name = display_name.encode("utf-16-be")[:0x80]
    data[0x411:0x411 + len(encoded_name)] = encoded_name

    # Block 0 in backing is the hash table block; data block 0 is backing block 1 (file table);
    # file payloads start at data block 1 (backing block 2).
    file_table = bytearray(block_size)
    payload_blocks = bytearray()
    next_block = 1
    entry_offset = 0
    for name, content in files.items():
        blocks_needed = max(1, (len(content) + block_size - 1) // block_size)
        name_bytes = name.encode("latin-1")
        file_table[entry_offset:entry_offset + len(name_bytes)] = name_bytes
        file_table[entry_offset + 0x28] = 0x40 | len(name_bytes)  # contiguous file
        file_table[entry_offset + 0x29:entry_offset + 0x2C] = blocks_needed.to_bytes(3, "little")
        file_table[entry_offset + 0x2C:entry_offset + 0x2F] = blocks_needed.to_bytes(3, "little")
        file_table[entry_offset + 0x2F:entry_offset + 0x32] = next_block.to_bytes(3, "little")
        struct.pack_into(">h", file_table, entry_offset + 0x32, -1)
        struct.pack_into(">I", file_table, entry_offset + 0x34, len(content))
        entry_offset += 0x40
        padded = content + bytes(blocks_needed * block_size - len(content))
        payload_blocks.extend(padded)
        next_block += blocks_needed

    hash_table = bytearray(block_size)
    return bytes(data) + bytes(hash_table) + bytes(file_table) + bytes(payload_blocks)


class TestCommonAndPaths(unittest.TestCase):
    def test_constants_are_lavender_shift_fh2(self):
        self.assertEqual(common.TITLE_ID, "4D530AA4")
        self.assertEqual(common.REPOSITORY_URL, "https://github.com/arcanite24/lavender-shift")
        self.assertEqual(common.EVENT_PREFIX, "::lavender::")
        self.assertTrue(common.EXECUTABLE.startswith("lavender_shift"))
        self.assertTrue(common.EXTRACTOR.startswith("lavender_shift_archive_extract"))

    def test_env_overrides_for_roots(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            env = {
                "LAVENDER_SHIFT_STATE_ROOT": str(root / "state"),
                "LAVENDER_SHIFT_GAME_ROOT": str(root / "disc"),
                "LAVENDER_SHIFT_UPDATE_ROOT": str(root / "update"),
                "LAVENDER_SHIFT_INSTALL_ROOT": str(root / "install"),
            }
            with mock.patch.dict(os.environ, env, clear=False):
                self.assertEqual(common.default_state_root(), (root / "state").resolve())
                self.assertEqual(common.default_game_root(), (root / "disc").resolve())
                self.assertEqual(common.default_update_root(), (root / "update").resolve())
                installed, portable = common.install_root()
                self.assertEqual(installed, (root / "install").resolve())
                self.assertFalse(portable)

    def test_portable_install_root_and_paths_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            launcher = Path(tmp) / "launcher"
            launcher.mkdir()
            (launcher / common.PORTABLE_MARKER).write_text("1", encoding="utf-8")
            check_dir = Path(tmp) / "check_target"
            code, out, _ = _run_cli(["paths", "--launcher-dir", str(launcher),
                                     "--check", str(check_dir), "--json"])
            self.assertEqual(code, 0)
            payload = json.loads(out)
            self.assertEqual(payload["result"], "ok")
            self.assertEqual(payload["title_id"], "4D530AA4")
            self.assertTrue(payload["portable"])
            self.assertEqual(Path(payload["install_root"]), (launcher / "data").resolve())
            self.assertTrue(payload["check"]["writable"])
            self.assertIn("update_root", payload)

    def test_case_insensitive_lookup_and_atomic_json(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            nested = base / "SubDir" / "TargetFile.TXT"
            nested.parent.mkdir(parents=True)
            nested.write_text("hi", encoding="utf-8")
            found = common.path_ignoring_case(base, "subdir", "targetfile.txt")
            self.assertIsNotNone(found)
            self.assertEqual(found.resolve(), nested.resolve())

            json_path = base / "out" / "data.json"
            common.write_json_atomic(json_path, {"ok": True})
            self.assertEqual(json.loads(json_path.read_text(encoding="utf-8")), {"ok": True})


class TestConfig(unittest.TestCase):
    def test_get_apply_reset_restore_and_treasure_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            state = Path(tmp)
            code, out, _ = _run_cli(["config", "get", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            initial = json.loads(out)
            self.assertEqual(initial["schema"], "lavender-shift.graphics-settings.v2")
            self.assertEqual(initial["settings"]["native_renderer"], "native")
            self.assertEqual(initial["settings"]["native_quality"], 4)
            self.assertTrue(initial["settings"]["native_audio"])
            self.assertTrue(initial["settings"]["skip_intro_movies"])
            self.assertTrue(initial["settings"]["treasure_map"])
            self.assertEqual(initial["settings"]["frame_rate"], "display")

            code, out, _ = _run_cli([
                "config", "apply",
                "--state-root", str(state),
                "--native-renderer", "xenos",
                "--native-quality", "2",
                "--native-bypass-stage", "3",
                "--native-audio", "false",
                "--display-mode", "windowed",
                "--present-vsync-mode", "off",
                "--native-target-width", "1920",
                "--native-target-height", "1080",
                "--frame-rate", "60",
                "--skip-intro-movies", "false",
                "--windows-hdr", "true",
                "--hor-plus", "true",
                "--save-backups", "false",
                "--sync-folder", "/tmp/sync",
                "--music", "true",
                "--music-folder", "/tmp/music",
                "--music-shuffle", "true",
                "--music-volume", "65",
                "--anisotropy", "16",
                "--json",
            ])
            self.assertEqual(code, 0)
            applied = json.loads(out)
            s = applied["settings"]
            self.assertEqual(s["native_renderer"], "xenos")
            self.assertEqual(s["native_quality"], 2)
            self.assertEqual(s["native_bypass_stage"], 3)
            self.assertFalse(s["native_audio"])
            self.assertEqual(s["display_mode"], "windowed")
            self.assertFalse(s["fullscreen"])
            self.assertFalse(s["vsync"])
            self.assertEqual(s["native_target_width"], 1920)
            self.assertEqual(s["native_target_height"], 1080)
            self.assertEqual(s["frame_rate"], "60")
            self.assertFalse(s["skip_intro_movies"])
            self.assertTrue(s["windows_hdr"])
            self.assertTrue(s["hor_plus"])
            self.assertFalse(s["save_backups"])
            self.assertEqual(s["sync_folder"], "/tmp/sync")
            self.assertTrue(s["music"])
            self.assertEqual(s["music_folder"], "/tmp/music")
            self.assertTrue(s["music_shuffle"])
            self.assertEqual(s["music_volume"], 65)
            self.assertEqual(s["anisotropy"], 16)

            cfg_file = state / "config" / "lavender_shift.toml"
            self.assertTrue(cfg_file.is_file())
            raw = cfg_file.read_text(encoding="utf-8")
            self.assertIn("lavender_config_schema = 31", raw)
            self.assertIn('lavender_sync_folder = "/tmp/sync"', raw)

            code, out, _ = _run_cli(["config", "treasure-map", "off",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            self.assertFalse(json.loads(out)["settings"]["treasure_map"])

            code, out, _ = _run_cli(["config", "reset", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            reset = json.loads(out)
            self.assertEqual(reset["settings"]["native_renderer"], "native")
            self.assertIsNotNone(reset["backup_path"])

            code, out, _ = _run_cli(["config", "restore", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            restored = json.loads(out)
            self.assertEqual(restored["settings"]["native_renderer"], "xenos")
            self.assertFalse(restored["settings"]["treasure_map"])

    def test_schema_migration_and_unsupported_schema_rejected(self):
        legacy = "lavender_config_schema = 25\nocclusion_query = true\nclear_memory_page_state = true\n"
        updated = config.apply_settings(legacy, {"game_preset": "console"})
        self.assertNotIn("occlusion_query", updated)
        self.assertEqual(config.get_value(updated, "lavender_config_schema", None), "31")
        self.assertEqual(config.get_value(updated, "clear_memory_page_state", None), "false")
        self.assertEqual(config.get_value(updated, "lavender_frame_rate", None), "30")
        self.assertEqual(config.get_value(updated, "keybind_a", None), "LMB,Space")

        with self.assertRaises(common.CommandError):
            config.check_schema("lavender_config_schema = 999\n")


class TestHardware(unittest.TestCase):
    def test_classify_tier_and_recommendations(self):
        ultra_gpu = hardware.gpu_record("NVIDIA GeForce RTX 4090", True, 24 << 30,
                                        hardware.VULKAN_13, 0x10DE)
        self.assertEqual(hardware.classify_tier(ultra_gpu), "desktop_ultra")
        rec = hardware.recommend(ultra_gpu, 16, 8, 144)
        self.assertEqual(rec["preset"], "performance_120")
        self.assertEqual(rec["tier"], "desktop_ultra")
        self.assertIsNone(rec["warning"])

        mid_gpu = hardware.gpu_record("AMD Radeon RX 6600", True, 8 << 30,
                                      hardware.VULKAN_13, 0x1002)
        self.assertEqual(hardware.classify_tier(mid_gpu), "desktop_high")
        self.assertEqual(hardware.recommend(mid_gpu, 12, 6, 60)["preset"], "low_spec_60")

        igpu = hardware.gpu_record("Intel UHD 620", False, 2 << 30, hardware.VULKAN_13, 0x8086)
        self.assertEqual(hardware.classify_tier(igpu), "pc_handheld")
        self.assertEqual(hardware.recommend(igpu, 4, 2, 60)["preset"], "ultra_low_30")
        self.assertEqual(hardware.recommend(igpu, 4, 3, 60)["preset"], "balanced_40")

        old_vk = hardware.gpu_record("Old GPU", True, 4 << 30, (1 << 22) | (2 << 12), 0x10DE)
        self.assertIn("Vulkan 1.3", hardware.recommend(old_vk, 8, 4, 60)["warning"])

        sw_gpu = hardware.gpu_record("llvmpipe", False, 16 << 30, hardware.VULKAN_13, 0, software=True)
        self.assertIn("software Vulkan", hardware.recommend(sw_gpu, 8, 4, 60)["warning"])
        self.assertIn("No Vulkan GPU", hardware.recommend(None, 8, 4, 60)["warning"])

    def test_hardware_cli_json_schema(self):
        fake_gpu = hardware.gpu_record("NVIDIA GeForce RTX 4080", True, 16 << 30,
                                       hardware.VULKAN_13, 0x10DE)
        with mock.patch.object(hardware, "load_loader", return_value=(object(), "vulkan-1.dll")), \
             mock.patch.object(hardware, "probe_vulkan", return_value=fake_gpu), \
             mock.patch.object(hardware, "physical_cores", return_value=8):
            code, out, _ = _run_cli(["hardware", "--refresh-hz", "144", "--json"])
        self.assertEqual(code, 0)
        payload = json.loads(out)
        self.assertEqual(payload["result"], "ok")
        self.assertTrue(payload["vulkan"]["available"])
        self.assertEqual(payload["gpu"]["name"], "NVIDIA GeForce RTX 4080")
        self.assertEqual(payload["recommendation"]["preset"], "performance_120")
        self.assertEqual(payload["recommendation"]["tier"], "desktop_ultra")
        self.assertIn("RTX 4080", payload["description"])
        self.assertIn("nvidia.com", payload["driver_page"])


class TestSaves(unittest.TestCase):
    def setUp(self):
        self._env = mock.patch.dict(os.environ, {"LAVENDER_SHIFT_TEST_ALLOW_RUNNING_GAME": "1"})
        self._env.start()

    def tearDown(self):
        self._env.stop()

    def _write_profile(self, root: Path, xuid: str, content: bytes = b"PROFILE") -> Path:
        target = root / xuid / common.TITLE_ID / "00000001" / "ForzaProfile" / "ForzaProfile"
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content)
        return target

    def test_usable_xuid(self):
        self.assertTrue(saves.usable_xuid(common.DEFAULT_XUID))
        self.assertTrue(saves.usable_xuid("E000123456789ABC"))
        self.assertFalse(saves.usable_xuid("0000000000000000"))
        self.assertFalse(saves.usable_xuid("0040000000000001"))  # reserved bit
        self.assertFalse(saves.usable_xuid("SHORT"))

    def test_xenia_import_and_default_profile(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            state = root / "state"
            state.mkdir()
            xenia_content = root / "xenia" / "content"
            self._write_profile(xenia_content, "E0000123456789AB", b"XENIA_FH2_SAVE")

            code, out, _ = _run_cli([
                "import-save", "--xenia", str(xenia_content / "E0000123456789AB" / "4D530AA4"),
                "--state-root", str(state), "--json",
            ])
            self.assertEqual(code, 0)
            res = json.loads(out)
            self.assertEqual(res["xuid"], "E0000123456789AB")
            self.assertTrue(res["previous_save_kept"])
            copied = state / "user" / "E0000123456789AB" / "4D530AA4" / "00000001" / "ForzaProfile" / "ForzaProfile"
            self.assertEqual(copied.read_bytes(), b"XENIA_FH2_SAVE")
            self.assertEqual(saves.selected_xuid(state), "E0000123456789AB")

            # Duplicate import must refuse without modifying existing save
            code2, out2, _ = _run_cli([
                "import-save", "--xenia", str(xenia_content / "E0000123456789AB" / "4D530AA4"),
                "--state-root", str(state), "--json",
            ])
            self.assertEqual(code2, 1)
            self.assertEqual(json.loads(out2)["result"], "error")

            # Reset to default profile
            code3, out3, _ = _run_cli(["import-save", "--default-profile",
                                       "--state-root", str(state), "--json"])
            self.assertEqual(code3, 0)
            self.assertEqual(json.loads(out3)["xuid"], common.DEFAULT_XUID)

    def test_install_import_zip_backs_up_and_preserves_dlc(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            state = root / "state"
            # Existing profile + shared Marketplace DLC in destination state
            self._write_profile(state / "user", common.DEFAULT_XUID, b"OLD_SAVE")
            dlc_file = state / "user" / common.CONTENT_USER / common.TITLE_ID / "00000002" / "pkg" / "a.bin"
            dlc_file.parent.mkdir(parents=True, exist_ok=True)
            dlc_file.write_bytes(b"DLC")

            # Build source install ZIP containing both user/ and user-modded/
            src_install = root / "other" / ".local" / "user"
            self._write_profile(src_install / "user", "E000AAAABBBBCCCC", b"NEW_SAVE")
            self._write_profile(src_install / "user-modded", "E000AAAABBBBCCCC", b"MODDED_SAVE")
            zip_path = root / "backup.zip"
            with zipfile.ZipFile(zip_path, "w") as archive:
                for p in (root / "other").rglob("*"):
                    if p.is_file():
                        archive.write(p, p.relative_to(root / "other").as_posix())

            code, out, _ = _run_cli(["import-save", str(zip_path),
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            res = json.loads(out)
            self.assertEqual(res["imported_profiles"], ["E000AAAABBBBCCCC"])
            self.assertEqual(res["imported_modded_profiles"], ["E000AAAABBBBCCCC"])
            self.assertIsNotNone(res["backup"])
            self.assertEqual(res["xuid"], "E000AAAABBBBCCCC")
            # Shared DLC was untouched
            self.assertEqual(dlc_file.read_bytes(), b"DLC")
            # Old profile was backed up
            self.assertTrue((Path(res["backup"]) / "user" / common.DEFAULT_XUID).is_dir())

            # Self-import must be refused
            code_self, _, _ = _run_cli(["import-save", str(state),
                                        "--state-root", str(state), "--json"])
            self.assertEqual(code_self, 1)

            # Unsafe ZIP path traversal must be refused
            evil_zip = root / "evil.zip"
            with zipfile.ZipFile(evil_zip, "w") as archive:
                archive.writestr("../escape.txt", "nope")
            code_evil, _, _ = _run_cli(["import-save", str(evil_zip),
                                        "--state-root", str(state), "--json"])
            self.assertEqual(code_evil, 1)


class TestMods(unittest.TestCase):
    def setUp(self):
        self._env = mock.patch.dict(os.environ, {"LAVENDER_SHIFT_TEST_ALLOW_RUNNING_GAME": "1"})
        self._env.start()

    def tearDown(self):
        self._env.stop()

    def _create_mod_dir(self, parent: Path, name: str, toml_extra: str = "",
                        subdirs: tuple[str, ...] = (), patches_toml: bool = False) -> Path:
        folder = parent / name
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "mod.toml").write_text(
            f'name = "{name}"\n'
            f'title = "{name.title()}"\n'
            f'version = "1.0"\n'
            f'author = "Tester"\n'
            f'description = "Test mod {name}."\n'
            f'abi = 1\n'
            + toml_extra,
            encoding="utf-8",
        )
        for sub in subdirs:
            (folder / sub).mkdir(exist_ok=True)
        if patches_toml:
            (folder / "patches.toml").write_text("# patches\n", encoding="utf-8")
        return folder

    def test_full_mod_lifecycle_and_mod_catalog_schema(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            state = root / "state"
            src = root / "downloads"

            # Empty list
            code, out, _ = _run_cli(["mods", "list", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            empty = json.loads(out)
            self.assertEqual(empty["mods"], [])
            self.assertEqual(empty["save"]["kind"], "own")
            self.assertEqual(empty["build"], "title update v2")

            # Create base_mod (shares_save), dep_mod (requires base_mod + options),
            # conflict_mod (conflicts with dep_mod), and profile_mod (own-mod-save).
            base_dir = self._create_mod_dir(src, "base_mod", 'shares_save = true\n',
                                            patches_toml=True)
            dep_dir = self._create_mod_dir(
                src, "dep_mod",
                'requires = ["base_mod"]\n'
                '[[option]]\n'
                'key = "pace"\n'
                'title = "Career pace"\n'
                'default = "1"\n'
                'choices = [{ value = "1", label = "Normal" }, { value = "2", label = "Double" }]\n',
                subdirs=("db",),
            )
            conflict_dir = self._create_mod_dir(src, "conflict_mod", 'conflicts = ["dep_mod"]\n')
            profile_dir = self._create_mod_dir(src, "profile_mod", 'profile = "custom_career"\n')

            # Package dep_mod as ZIP to test ZIP install
            dep_zip = src / "dep_mod.zip"
            with zipfile.ZipFile(dep_zip, "w") as archive:
                for p in dep_dir.rglob("*"):
                    if p.is_file():
                        archive.write(p, f"dep_mod/{p.relative_to(dep_dir).as_posix()}")

            for target in (base_dir, dep_zip, conflict_dir, profile_dir):
                code, out, _ = _run_cli(["mods", "install", str(target),
                                         "--state-root", str(state), "--json"])
                self.assertEqual(code, 0, out)

            # Reinstall without --replace fails, with --replace succeeds
            code_dup, _, _ = _run_cli(["mods", "install", str(base_dir),
                                       "--state-root", str(state), "--json"])
            self.assertEqual(code_dup, 1)
            code_rep, _, _ = _run_cli(["mods", "install", str(base_dir), "--replace",
                                       "--state-root", str(state), "--json"])
            self.assertEqual(code_rep, 0)

            # Enable dep_mod -> auto-enables base_mod and switches save to modded (db dir)
            code, out, _ = _run_cli(["mods", "enable", "dep_mod",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            enabled = json.loads(out)
            self.assertEqual(enabled["also_enabled"], ["base_mod"])
            self.assertEqual(enabled["save"]["kind"], "modded")
            self.assertEqual(enabled["save"]["profile"], "user-modded")

            # Verify ModCatalog.cs required fields on every ModEntry
            entry = next(m for m in enabled["mods"] if m["name"] == "dep_mod")
            for required_key in (
                "name", "title", "version", "author", "description", "url", "images",
                "enabled", "builtin", "managed_by", "shares_save", "profile",
                "contents", "builds", "requires", "conflicts", "options", "problems",
            ):
                self.assertIn(required_key, entry)
            self.assertEqual(entry["options"][0]["value"], "1")

            # Change mod option
            code, out, _ = _run_cli(["mods", "option", "dep_mod", "pace", "2",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            entry = next(m for m in json.loads(out)["mods"] if m["name"] == "dep_mod")
            self.assertEqual(entry["options"][0]["value"], "2")

            # Invalid option value fails
            code_bad_opt, _, _ = _run_cli(["mods", "option", "dep_mod", "pace", "999",
                                           "--state-root", str(state), "--json"])
            self.assertEqual(code_bad_opt, 1)

            # Conflict refused
            code_clash, _, _ = _run_cli(["mods", "enable", "conflict_mod",
                                         "--state-root", str(state), "--json"])
            self.assertEqual(code_clash, 1)

            # Move load order
            code, out, _ = _run_cli(["mods", "move", "dep_mod", "up",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            ordered = [m["name"] for m in json.loads(out)["mods"] if m["enabled"]]
            self.assertEqual(ordered, ["dep_mod", "base_mod"])

            # Own-mod-save profile
            code, out, _ = _run_cli(["mods", "enable", "profile_mod",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(out)["save"]["kind"], "own-mod-save")
            self.assertEqual(json.loads(out)["save"]["profile"], "user-custom_career")

            # Disable dep_mod & profile_mod -> only base_mod (shares_save=true) remains -> own save
            _run_cli(["mods", "disable", "dep_mod", "--state-root", str(state), "--json"])
            code, out, _ = _run_cli(["mods", "disable", "profile_mod",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(out)["save"]["kind"], "own")

            # Remove mod
            code, out, _ = _run_cli(["mods", "remove", "conflict_mod",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            self.assertNotIn("conflict_mod", [m["name"] for m in json.loads(out)["mods"]])


class TestDlc(unittest.TestCase):
    def setUp(self):
        self._env = mock.patch.dict(os.environ, {"LAVENDER_SHIFT_TEST_ALLOW_RUNNING_GAME": "1"})
        self._env.start()

    def tearDown(self):
        self._env.stop()

    def test_import_enable_disable_and_reject_wrong_title(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            state = root / "state"
            pkg_id = "4D530AA400000001"
            valid_stfs = root / pkg_id
            valid_stfs.write_bytes(_make_stfs(0x4D530AA4, "FH2 Test Pack", {"car.bin": b"CAR_DATA"}))

            # Empty status
            code, out, _ = _run_cli(["dlc", "status", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(out)["packages"], [])

            # Import valid FH2 STFS
            code, out, _ = _run_cli(["dlc", "import", str(valid_stfs),
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0, out)
            res = json.loads(out)
            self.assertEqual(res["enabled"], 0)
            self.assertEqual(len(res["packages"]), 1)
            self.assertEqual(res["packages"][0]["package_id"], pkg_id)
            self.assertEqual(res["packages"][0]["display_name"], "FH2 Test Pack")
            self.assertFalse(res["packages"][0]["enabled"])
            self.assertEqual(res["packages"][0]["status"], "gameplay_unverified")

            # Enable -> active
            code, out, _ = _run_cli(["dlc", "enable", pkg_id,
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            res = json.loads(out)
            self.assertEqual(res["enabled"], 1)
            self.assertTrue(res["packages"][0]["enabled"])
            self.assertTrue((state / dlc.ACTIVE_REL / pkg_id / "car.bin").is_file())

            # Disable -> disabled
            code, out, _ = _run_cli(["dlc", "disable", pkg_id,
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(out)["enabled"], 0)

            # Reject FH1 (4D5309C9) STFS package
            wrong_stfs = root / "4D5309C900000001"
            wrong_stfs.write_bytes(_make_stfs(0x4D5309C9, "Wrong Game", {"a.bin": b"X"}))
            code_bad, out_bad, _ = _run_cli(["dlc", "import", str(wrong_stfs),
                                             "--state-root", str(state), "--json"])
            self.assertEqual(code_bad, 1)
            self.assertIn("4D5309C9", json.loads(out_bad)["error"])


class TestRadio(unittest.TestCase):
    def test_fh2_slots_station_workflow_and_host_music(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            state = root / "state"
            music = root / "tracks"
            music.mkdir()
            song = music / "01_track.mp3"
            song.write_bytes(b"ID3" + b"\x00" * 32)
            logo = root / "logo.png"
            logo.write_bytes(_make_png())

            code, out, _ = _run_cli(["radio", "list", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            listing = json.loads(out)
            self.assertEqual(listing["free_slots"], ["Radio1", "Radio2", "Radio3"])

            code, out, _ = _run_cli(["radio", "create", "Eurobeat FM",
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            created = json.loads(out)
            self.assertEqual(created["stations"][0]["slot"], "Radio1")
            self.assertEqual(created["stations"][0]["replaces"], "HORIZON PULSE")

            _run_cli(["radio", "rename", "Radio1", "Riviera FM",
                      "--state-root", str(state), "--json"])
            _run_cli(["radio", "add", "Radio1", str(music),
                      "--state-root", str(state), "--json"])
            _run_cli(["radio", "mode", "Radio1", "add",
                      "--state-root", str(state), "--json"])
            code, out, _ = _run_cli(["radio", "logo", "Radio1", str(logo),
                                     "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            st = json.loads(out)["stations"][0]
            self.assertEqual(st["name"], "Riviera FM")
            self.assertEqual(st["mode"], "add")
            self.assertEqual(st["tracks"], 1)
            self.assertIsNotNone(st["logo"])

            # Build custom_radio mod
            code, out, _ = _run_cli(["radio", "build", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0, out)
            built = json.loads(out)
            self.assertEqual(built["result"], "built")
            self.assertEqual(built["tracks"], 1)
            self.assertIn("custom_radio", mods.enabled_mods(mods.config_path(state)))

            # Host music cvars (lavender_music*)
            code, out, _ = _run_cli([
                "radio", "host-music", "--enable", "--folder", str(music),
                "--shuffle", "true", "--volume", "75",
                "--state-root", str(state), "--json",
            ])
            self.assertEqual(code, 0)
            hm = json.loads(out)["host_music"]
            self.assertTrue(hm["enabled"])
            self.assertTrue(hm["shuffle"])
            self.assertEqual(hm["volume"], 75)

            # Delete station and rebuild removes mod cleanly
            _run_cli(["radio", "delete", "Radio1", "--state-root", str(state), "--json"])
            code, out, _ = _run_cli(["radio", "build", "--state-root", str(state), "--json"])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(out)["result"], "removed")
            self.assertNotIn("custom_radio", mods.enabled_mods(mods.config_path(state)))


class TestShadersSteamDeckAndDispatch(unittest.TestCase):
    def test_shaders_helpers_and_event_prefix(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            state = root / "state"
            route = root / "route"
            (route / "cache" / "shaders" / "shareable").mkdir(parents=True)
            (route / "cache" / "shaders" / "shareable" / "4D530AA4.fbo.vk.xpso").write_bytes(b"X")
            (route / "logs").mkdir(parents=True)
            (route / "logs" / "s.jsonl").write_text(
                json.dumps({"event": "fh2.aot_precompile.complete", "pipelines": 42, "elapsed_ms": 100})
                + "\n" + json.dumps({"event": "fh2.render_test.complete"}) + "\n",
                encoding="utf-8",
            )
            self.assertEqual(shaders.keep_storage(route, state), 1)
            self.assertEqual(len(shaders.stored(state / "cache")), 1)
            self.assertTrue(shaders.route_completed(route))
            self.assertEqual(shaders.precompile_completed(route)["pipelines"], 42)

            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                shaders.event(50, "Compiling.", True)
            self.assertTrue(err.getvalue().startswith("::lavender::"))

    def test_steam_vdf_roundtrip_and_script(self):
        sample = {"shortcuts": {"0": {"appid": -12345, "AppName": "Lavender Shift", "tags": {}}}}
        dumped = steam.dump_vdf(sample)
        parsed, pos = steam.parse_vdf(dumped)
        self.assertEqual(parsed, sample)
        self.assertEqual(pos, len(dumped))
        self.assertGreaterEqual(steam.shortcut_app_id('"/tmp/a.sh"', "Lavender Shift"), 0x80000000)

        with tempfile.TemporaryDirectory() as tmp:
            script = steam.write_script(Path(tmp) / "user", Path(tmp) / "lavender-shift.sh")
            text = script.read_text(encoding="utf-8")
            self.assertIn("tools/lavender.py launch", text)

    def test_deck_build_directory_prefers_v3(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            v3 = root / "out" / "build" / "linux-amd64-v3"
            rel = root / "out" / "build" / "linux-amd64-release"
            rel.mkdir(parents=True)
            (rel / "lavender_shift").write_bytes(b"ELF")
            args = argparse.Namespace(build_directory=None, configuration="Release")
            self.assertEqual(deck.build_directory(args, root=root), rel)
            v3.mkdir(parents=True)
            (v3 / "lavender_shift").write_bytes(b"ELF")
            self.assertEqual(deck.build_directory(args, root=root), v3)

    def test_top_level_help_and_forwarded_entrypoints(self):
        code, out, _ = _run_cli(["--help"])
        self.assertEqual(code, 0)
        for sub in ("launch", "setup", "android", "mac", "crash-report",
                    "paths", "config", "hardware", "import-save", "mods",
                    "dlc", "radio", "prepare-shaders", "shortcuts", "deck"):
            self.assertIn(sub, out)

        # Forwarded existing tools: crash-report, setup, android, mac
        with tempfile.TemporaryDirectory() as tmp:
            code, out, _ = _run_cli(["crash-report", "pending",
                                     "--state-root", tmp, "--json"])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(out), {"pending": False})

        code, out, _ = _run_cli(["setup", "--help"])
        self.assertEqual(code, 0)
        self.assertIn("disc", out)

        code, out, _ = _run_cli(["android", "--help"])
        self.assertEqual(code, 0)
        self.assertIn("push-data", out)

        code, out, _ = _run_cli(["mac", "--help"])
        self.assertEqual(code, 0)
        self.assertIn("shaders", out)

        code, out, _ = _run_cli(["deck", "--help"])
        self.assertEqual(code, 0)
        self.assertIn("shortcut", out)

    def test_launch_validation_and_mocked_execution(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = root / "build"
            disc = root / "disc"
            update = root / "update"
            state = root / "state"
            build.mkdir()

            # Missing executable -> not-built
            code, out, _ = _run_cli([
                "launch", "--build-directory", str(build), "--game-root", str(disc),
                "--update-root", str(update), "--state-root", str(state),
                "--skip-shader-preparation", "--json",
            ])
            self.assertEqual(code, 1)
            self.assertEqual(json.loads(out)["reason"], "not-built")

            # Create fake executable, missing disc -> game-files-missing
            (build / common.EXECUTABLE).write_bytes(b"EXE")
            code, out, _ = _run_cli([
                "launch", "--build-directory", str(build), "--game-root", str(disc),
                "--update-root", str(update), "--state-root", str(state),
                "--skip-shader-preparation", "--json",
            ])
            self.assertEqual(code, 1)
            self.assertEqual(json.loads(out)["reason"], "game-files-missing")

            # Create fake disc + update and mock Popen -> normal-exit + ::lavender:: event
            disc.mkdir()
            (disc / "default.xex").write_bytes(b"XEX2")
            update.mkdir()

            fake_proc = mock.MagicMock()
            fake_proc.pid = 4242
            fake_proc.wait.return_value = 0
            with mock.patch.dict(os.environ, {"LAVENDER_SHIFT_TEST_ALLOW_RUNNING_GAME": "1"}), \
                 mock.patch.object(lavender.subprocess, "Popen", return_value=fake_proc) as popen:
                code, out, err = _run_cli([
                    "launch", "--build-directory", str(build), "--game-root", str(disc),
                    "--update-root", str(update), "--state-root", str(state),
                    "--skip-shader-preparation", "--hidden", "--json",
                    "--", "--lavender_native_renderer=native",
                ])
            self.assertEqual(code, 0)
            payload = json.loads(out)
            self.assertEqual(payload["result"], "normal-exit")
            self.assertEqual(payload["process_id"], 4242)
            self.assertIn("::lavender::", err)
            called_cmd = popen.call_args[0][0]
            self.assertIn("--xex_apply_patches=true", called_cmd)
            self.assertIn("--audio_mute=true", called_cmd)
            self.assertIn("--lavender_native_renderer=native", called_cmd)

            # Special exit 1306 -> config-unavailable pointing to lavender_shift.toml
            fake_proc.wait.return_value = 1306
            with mock.patch.dict(os.environ, {"LAVENDER_SHIFT_TEST_ALLOW_RUNNING_GAME": "1"}), \
                 mock.patch.object(lavender.subprocess, "Popen", return_value=fake_proc):
                code, out, _ = _run_cli([
                    "launch", "--build-directory", str(build), "--game-root", str(disc),
                    "--update-root", str(update), "--state-root", str(state),
                    "--skip-shader-preparation", "--json",
                ])
            self.assertEqual(code, 1)
            payload = json.loads(out)
            self.assertEqual(payload["result"], "config-unavailable")
            self.assertTrue(payload["config"].endswith("lavender_shift.toml"))


if __name__ == "__main__":
    unittest.main()
