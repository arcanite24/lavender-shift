"""Unit tests for Android Console Port v2 (toolchain config, build script, Java/manifest)."""

from __future__ import annotations

import importlib.util
import json
import re
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
TOOLCHAIN_PATH = ROOT / "config" / "android-toolchain.json"
ANDROID_DIR = ROOT / "android"
JAVA_DIR = ANDROID_DIR / "java" / "studio" / "deimos" / "lavendershift"
SETUP_PY = ROOT / "tools" / "lavender_setup.py"
ANDROID_PY = ROOT / "tools" / "lavender_android.py"

if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

SPEC = importlib.util.spec_from_file_location("lavender_android", ANDROID_PY)
assert SPEC and SPEC.loader
ANDROID_MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ANDROID_MOD)

SETUP_SPEC = importlib.util.spec_from_file_location("lavender_setup", SETUP_PY)
assert SETUP_SPEC and SETUP_SPEC.loader
SETUP_MOD = importlib.util.module_from_spec(SETUP_SPEC)
SETUP_SPEC.loader.exec_module(SETUP_MOD)

SHA256_RE = re.compile(r"^[0-9A-F]{64}$")
ANDROID_NS = "{http://schemas.android.com/apk/res/android}"


class AndroidToolchainSchemaTests(unittest.TestCase):
    def setUp(self) -> None:
        self.cfg = json.loads(TOOLCHAIN_PATH.read_text(encoding="utf-8"))

    def test_identity_and_sdk_pins(self) -> None:
        self.assertEqual(self.cfg["schema_version"], 1)
        self.assertEqual(self.cfg["package"], "studio.deimos.lavendershift")
        self.assertEqual(self.cfg["activity"], "studio.deimos.lavendershift.LavenderShiftActivity")
        self.assertEqual(self.cfg["abi"], "arm64-v8a")
        self.assertGreaterEqual(self.cfg["min_sdk"], 33)
        self.assertGreaterEqual(self.cfg["target_sdk"], self.cfg["min_sdk"])
        self.assertEqual(self.cfg["jdk_major"], 17)
        self.assertEqual(self.cfg["configure_preset"], "android-arm64-release")
        sdk = self.cfg["android_sdk"]
        self.assertIn(f"ndk;{sdk['ndk']}", sdk["packages"])
        self.assertIn(f"build-tools;{sdk['build_tools']}", sdk["packages"])
        self.assertIn(f"platforms;{sdk['platform']}", sdk["packages"])
        self.assertIn("platform-tools", sdk["packages"])

    def test_bootstrap_block_has_pinned_cmdline_tools_and_jdk17(self) -> None:
        boot = self.cfg["bootstrap"]
        self.assertEqual(boot["android_sdk_path"], ".local/toolchain/android-sdk")
        cmd = boot["cmdline_tools"]
        self.assertTrue(cmd["url"].startswith("https://dl.google.com/android/repository/commandlinetools-"))
        self.assertRegex(cmd["sha256"], SHA256_RE)
        self.assertGreater(cmd["bytes"], 100_000_000)
        self.assertIn("license_url", cmd)

        jdk = boot["jdk"]
        self.assertTrue(jdk["version"].startswith("17."))
        self.assertIn("adoptium/temurin17-binaries", jdk["url"])
        self.assertRegex(jdk["sha256"], SHA256_RE)
        self.assertGreater(jdk["bytes"], 100_000_000)
        self.assertTrue(jdk["install_path"].startswith(".local/toolchain/jdk-17."))
        self.assertIn("license_url", jdk)

    def test_direct_and_driver_pins_have_valid_sha256(self) -> None:
        for group in ("ndk", "platform_tools"):
            for host in ("windows", "linux"):
                entry = self.cfg["direct"][group][host]
                self.assertTrue(entry["url"].startswith("https://"))
                self.assertRegex(entry["sha256"], SHA256_RE)
                self.assertGreater(entry["bytes"], 0)
        driver = self.cfg["drivers"]["turnip-gen8-v37"]
        self.assertTrue(driver["url"].startswith("https://"))
        self.assertRegex(driver["sha256"], SHA256_RE)
        self.assertGreater(driver["bytes"], 0)


class LavenderAndroidHelpersTests(unittest.TestCase):
    def test_bundled_drivers_order_and_notices(self) -> None:
        self.assertEqual(ANDROID_MOD.BUNDLED_DRIVERS[0], "turnip-shift-v1")
        self.assertIn("turnip-gen8-v37", ANDROID_MOD.BUNDLED_DRIVERS)
        for name in ANDROID_MOD.BUNDLED_DRIVERS:
            notice = ANDROID_DIR / "drivers" / name / "NOTICE.txt"
            self.assertTrue(notice.is_file(), f"Missing notice for {name}")
            text = notice.read_text(encoding="utf-8")
            self.assertIn("MIT", text)
            self.assertIn("Mesa", text)

    def test_bundled_driver_files_packages_so_and_notice(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp) / "work"
            drv = work / "drivers" / "turnip-shift-v1"
            drv.mkdir(parents=True)
            (drv / "vulkan.adreno.so").write_bytes(b"stub-so")
            (drv / "meta.json").write_text('{"name":"turnip-shift-v1"}\n', encoding="utf-8")

            entries = ANDROID_MOD.bundled_driver_files(work_dir=work, repo_root=ROOT, allow_download=False)
            asset_names = [asset for _, asset in entries]
            self.assertIn("assets/drivers/turnip-shift-v1/vulkan.adreno.so", asset_names)
            self.assertIn("assets/drivers/turnip-shift-v1/meta.json", asset_names)
            self.assertIn("assets/drivers/turnip-shift-v1/NOTICE.txt", asset_names)
            # Negative control: turnip-gen8-v37 has no .so in temp work dir, so must be skipped.
            self.assertFalse(any("turnip-gen8-v37" in asset for asset in asset_names))

    def test_bootstrap_paths_match_config(self) -> None:
        cfg = json.loads(TOOLCHAIN_PATH.read_text(encoding="utf-8"))
        self.assertEqual(ANDROID_MOD.LOCAL_SDK, ROOT / cfg["bootstrap"]["android_sdk_path"])
        self.assertEqual(ANDROID_MOD.LOCAL_JDK, ROOT / cfg["bootstrap"]["jdk"]["install_path"])

    def test_configured_and_cached_helpers(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.assertFalse(ANDROID_MOD.configured(d))
            (d / "CMakeCache.txt").write_text("LAVENDER_SHIFT_SHIFTGLUE_KIT:PATH=/tmp/kit\n", encoding="utf-8")
            self.assertFalse(ANDROID_MOD.configured(d))
            self.assertEqual(ANDROID_MOD._cached(d, "LAVENDER_SHIFT_SHIFTGLUE_KIT"), "/tmp/kit")
            self.assertIsNone(ANDROID_MOD._cached(d, "MISSING_KEY"))
            (d / "build.ninja").write_text("# ninja\n", encoding="utf-8")
            self.assertTrue(ANDROID_MOD.configured(d))

    def test_jdk_major_parsing(self) -> None:
        fake17 = mock.Mock(stdout="javac 17.0.20.1\n", stderr="")
        with mock.patch.object(ANDROID_MOD.subprocess, "run", return_value=fake17):
            self.assertEqual(ANDROID_MOD.jdk_major("javac"), 17)
        fake8 = mock.Mock(stdout="", stderr="javac 1.8.0_411\n")
        with mock.patch.object(ANDROID_MOD.subprocess, "run", return_value=fake8):
            self.assertEqual(ANDROID_MOD.jdk_major("javac"), 8)
        bad = mock.Mock(stdout="unknown\n", stderr="")
        with mock.patch.object(ANDROID_MOD.subprocess, "run", return_value=bad):
            self.assertIsNone(ANDROID_MOD.jdk_major("javac"))

    def test_build_manifest_schema(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fake_main = Path(tmp) / "libmain.so"
            fake_main.write_bytes(b"fake-main-payload")
            manifest = ANDROID_MOD._build_manifest("0.2.0", [fake_main])
            self.assertEqual(manifest["version"], "0.2.0")
            self.assertEqual(manifest["platform"], "android-arm64")
            self.assertEqual(manifest["executable"], "libmain.so")
            self.assertIn("built_utc", manifest)
            self.assertIn("created_utc", manifest)
            self.assertEqual(manifest["built_utc"], manifest["created_utc"])
            self.assertRegex(manifest["executable_sha256"], SHA256_RE)

    def test_version_reads_release_metadata(self) -> None:
        name, code = ANDROID_MOD._version()
        self.assertTrue(name)
        self.assertGreater(code, 0)


class AndroidManifestAndJavaSanityTests(unittest.TestCase):
    EXPECTED_JAVA_FILES = (
        "ConsoleSettingsView.java",
        "GameArchiveImporter.java",
        "HorizonBackdropView.java",
        "LauncherConfig.java",
        "LauncherTheme.java",
        "LavenderShiftActivity.java",
        "SetupActivity.java",
    )

    def test_manifest_and_xml_resources(self) -> None:
        manifest_path = ANDROID_DIR / "AndroidManifest.xml"
        root = ET.fromstring(manifest_path.read_text(encoding="utf-8"))
        features = {el.attrib.get(f"{ANDROID_NS}name"): el.attrib for el in root.findall("uses-feature")}
        self.assertIn("android.hardware.vulkan.version", features)
        self.assertEqual(features["android.hardware.vulkan.version"][f"{ANDROID_NS}version"], "0x403000")
        self.assertIn("android.hardware.type.pc", features)

        app = root.find("application")
        assert app is not None
        activities = {el.attrib[f"{ANDROID_NS}name"]: el for el in app.findall("activity")}
        self.assertIn("studio.deimos.lavendershift.SetupActivity", activities)
        self.assertIn("studio.deimos.lavendershift.LavenderShiftActivity", activities)

        setup = activities["studio.deimos.lavendershift.SetupActivity"]
        self.assertEqual(setup.attrib[f"{ANDROID_NS}screenOrientation"], "sensorLandscape")
        self.assertEqual(setup.attrib[f"{ANDROID_NS}launchMode"], "singleTask")

        game = activities["studio.deimos.lavendershift.LavenderShiftActivity"]
        self.assertEqual(game.attrib[f"{ANDROID_NS}process"], ":game")
        self.assertEqual(game.attrib[f"{ANDROID_NS}screenOrientation"], "sensorLandscape")
        self.assertEqual(game.attrib[f"{ANDROID_NS}launchMode"], "singleTask")
        self.assertEqual(game.attrib[f"{ANDROID_NS}preferMinimalPostProcessing"], "true")

        for rel in (
            "res/values/strings.xml",
            "res/values/colors.xml",
            "res/xml/shortcuts.xml",
            "res/xml/game_mode_config.xml",
            "res/mipmap-anydpi-v26/ic_launcher.xml",
        ):
            ET.fromstring((ANDROID_DIR / rel).read_text(encoding="utf-8"))

        shortcuts_text = (ANDROID_DIR / "res" / "xml" / "shortcuts.xml").read_text(encoding="utf-8")
        self.assertIn("studio.deimos.lavendershift.SETUP", shortcuts_text)
        self.assertIn("studio.deimos.lavendershift.SetupActivity", shortcuts_text)

    def test_java_sources_package_and_no_pinyon_leftovers(self) -> None:
        actual = sorted(p.name for p in JAVA_DIR.glob("*.java"))
        self.assertEqual(actual, sorted(self.EXPECTED_JAVA_FILES))
        for name in self.EXPECTED_JAVA_FILES:
            text = (JAVA_DIR / name).read_text(encoding="utf-8")
            self.assertTrue(
                text.startswith("package studio.deimos.lavendershift;"),
                f"{name} has wrong package declaration",
            )
            self.assertNotIn("studio.deimos.pinyonshift", text, f"{name} leaks pinyonshift package")
            self.assertNotIn("pinyon_shift_", text, f"{name} leaks pinyon_shift_ cvar prefix")
            self.assertNotIn("pinyon_shift.toml", text, f"{name} references pinyon_shift.toml")

    def test_game_archive_importer_hashes_match_lavender_setup(self) -> None:
        importer = (JAVA_DIR / "GameArchiveImporter.java").read_text(encoding="utf-8")
        self.assertIn("0x4D530AA4", importer)
        self.assertIn("0x7C7779D1", importer)
        self.assertIn("0x54FD9324", importer)
        for name, expected_sha in SETUP_MOD.SUPPORTED_DISC_MODULES.items():
            self.assertIn(name, importer)
            self.assertIn(expected_sha, importer, f"Missing disc hash for {name}")
        for name, expected_sha in SETUP_MOD.SUPPORTED_UPDATE_PATCHES.items():
            self.assertIn(name, importer)
            self.assertIn(expected_sha, importer, f"Missing update patch hash for {name}")

    def test_launcher_config_and_settings_use_lavender_keys_and_turnip_shift(self) -> None:
        cfg_java = (JAVA_DIR / "LauncherConfig.java").read_text(encoding="utf-8")
        settings_java = (JAVA_DIR / "ConsoleSettingsView.java").read_text(encoding="utf-8")
        activity_java = (JAVA_DIR / "LavenderShiftActivity.java").read_text(encoding="utf-8")
        setup_java = (JAVA_DIR / "SetupActivity.java").read_text(encoding="utf-8")

        for key in (
            "lavender_native_renderer",
            "lavender_native_target_width",
            "lavender_native_target_height",
            "lavender_native_render_scale_pct",
            "lavender_native_renderer_quality",
            "lavender_native_renderer_msaa",
            "lavender_frame_rate",
            "android_gpu_driver",
            "android_gpu_turbo",
        ):
            self.assertIn(key, cfg_java, f"LauncherConfig.java missing {key}")
            self.assertIn(key, settings_java, f"ConsoleSettingsView.java missing {key}")

        self.assertIn('"turnip-shift-v1"', cfg_java)
        self.assertIn('"turnip-shift-v1"', activity_java)
        self.assertIn("returnToLauncher", activity_java)
        self.assertIn("exitApp", activity_java)
        self.assertIn("importGpuDriver", activity_java)

        # Verify Lavender Shift Wi-Fi share protocol preserved
        for token in (
            "47625",
            "47626",
            "LAVENDER-SHIFT-DISCOVER 1",
            "LAVENDER-SHIFT-HERE",
            "/lavender/v1/",
            "X-Lavender-Code",
        ):
            self.assertIn(token, setup_java, f"SetupActivity.java missing Wi-Fi token {token}")


if __name__ == "__main__":
    unittest.main()
