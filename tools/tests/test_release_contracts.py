"""Unit tests for Lavender Shift binary release, RecompLauncher, and toolchain contracts."""

from __future__ import annotations

import hashlib
import importlib.util
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import tomllib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def load_module(name: str, path: pathlib.Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def find_cmake() -> str | None:
    exe_name = "cmake.exe" if sys.platform == "win32" else "cmake"
    pinned = sorted((ROOT / ".local/toolchain").glob(f"cmake-*/bin/{exe_name}"))
    return str(pinned[0]) if pinned else shutil.which("cmake")


class ReleaseMetadataContractTests(unittest.TestCase):
    def test_release_json_binary_schema(self):
        data = json.loads((ROOT / "config/release.json").read_text(encoding="utf-8"))
        self.assertEqual(data["schema_version"], 2)
        self.assertEqual(data["release_kind"], "binary")
        self.assertEqual(data["product"], "lavender_shift")
        self.assertIn(data["channel"], ("stable", "preview"))
        self.assertRegex(data["version"], r"^[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?$")
        self.assertEqual(data["repository"], "https://github.com/arcanite24/lavender-shift")

    def test_recomplauncher_manifest_matches_fh2_and_check_launcher(self):
        checker = load_module("check_launcher", ROOT / "tools/check-launcher.py")
        manifest = json.loads((ROOT / "config/recomplauncher.json").read_text(encoding="utf-8"))
        self.assertEqual(checker.check_recomplauncher_manifest(manifest), [])
        self.assertIn("4D530AA4", manifest["game"]["label"])
        self.assertIn("LavenderShiftLauncher.exe", manifest["prepare"]["program"])
        self.assertIn("LavenderShiftLauncher", manifest["prepare"]["program"])

    def test_supported_dumps_and_updates_match_lavender_setup_hashes(self):
        setup = load_module("lavender_setup", ROOT / "tools/lavender_setup.py")
        symbols = tomllib.loads((ROOT / "config/fh2-symbols.toml").read_text(encoding="utf-8"))

        dumps = json.loads((ROOT / "config/supported-dumps.json").read_text(encoding="utf-8"))
        self.assertEqual(dumps["schema_version"], 1)
        self.assertEqual(dumps["policy"]["unknown_dump_action"], "reject")
        self.assertEqual(dumps["policy"]["system_update_extraction"], "skip")
        self.assertEqual(dumps["policy"]["original_input_mutation"], "never")
        self.assertEqual(len(dumps["dumps"]), 1)
        dump = dumps["dumps"][0]
        self.assertEqual(dump["title_id"], f"{setup.FH2_TITLE_ID:08X}")
        self.assertEqual(dump["media_id"], f"{setup.FH2_DISC_MEDIA_ID:08X}")
        dump_exes = {e["guest_path"]: e["sha256"] for e in dump["executables"]}
        self.assertEqual(dump_exes, setup.SUPPORTED_DISC_MODULES)
        for exe in dump["executables"]:
            self.assertGreater(exe["size_bytes"], 0)
            self.assertRegex(exe["sha256"], r"^[0-9A-F]{64}$")

        updates = json.loads((ROOT / "config/supported-title-updates.json").read_text(encoding="utf-8"))
        self.assertEqual(updates["schema_version"], 1)
        self.assertEqual(len(updates["updates"]), 1)
        upd = updates["updates"][0]
        self.assertEqual(upd["title_id"], f"{setup.FH2_TITLE_ID:08X}")
        self.assertEqual(upd["media_id"], f"{setup.FH2_UPDATE_MEDIA_ID:08X}")
        self.assertRegex(upd["package"]["sha256"], r"^[0-9A-F]{64}$")
        upd_files = {f["guest_path"]: f["sha256"] for f in upd["files"]}
        for name, expected_sha in setup.SUPPORTED_UPDATE_PATCHES.items():
            self.assertEqual(upd_files.get(name), expected_sha)
        self.assertIn("media.zip", upd_files)
        for f in upd["files"]:
            self.assertGreater(f["size_bytes"], 0)
            self.assertRegex(f["sha256"], r"^[0-9A-F]{64}$")
        default_base = next(
            m for m in upd["verified_bases"][0]["modules"] if m["guest_path"] == "default.xex"
        )
        self.assertEqual(default_base["image_sha256_prefix"], symbols["sha256"])

        dlc = json.loads((ROOT / "config/supported-dlc.json").read_text(encoding="utf-8"))
        self.assertEqual(dlc["schema_version"], 1)
        self.assertEqual(dlc["title_id"], f"{setup.FH2_TITLE_ID:08X}")
        self.assertEqual(dlc["packages"], [])

    def test_release_toolchain_pins_posix_vs18_extract_xiso_and_shiftglue_ef074092(self):
        tc = json.loads((ROOT / "config/release-toolchain.json").read_text(encoding="utf-8"))
        self.assertIn("repair_components_vs18", tc["visual_studio"])
        self.assertTrue(tc["visual_studio"]["repair_components_vs18"])
        for key in ("cmake", "ninja", "git", "xz", "llvm", "extract_xiso", "python"):
            self.assertTrue(tc[key]["url"].startswith("https://"), key)
            self.assertRegex(tc[key]["sha256"], r"^[0-9A-F]{64}$", key)
        for plat in ("linux-x86_64", "macos-arm64", "macos-x86_64"):
            self.assertIn(plat, tc["posix"])
            block = tc["posix"][plat]
            for tool_key in ("cmake", "ninja", "python"):
                self.assertTrue(block[tool_key]["url"].startswith("https://"), f"{plat}.{tool_key}")
                self.assertRegex(block[tool_key]["sha256"], r"^[0-9A-F]{64}$", f"{plat}.{tool_key}")
        self.assertTrue(tc["posix"]["linux-x86_64"]["sysroot"]["url"].startswith("https://"))
        self.assertRegex(tc["posix"]["linux-x86_64"]["sysroot"]["sha256"], r"^[0-9A-F]{64}$")
        self.assertTrue(tc["posix"]["linux-x86_64"]["llvm"]["url"].startswith("https://"))
        self.assertRegex(tc["posix"]["linux-x86_64"]["llvm"]["sha256"], r"^[0-9A-F]{64}$")

        # ShiftGlue pin must stay at ef074092...
        self.assertTrue(tc["rexglue"]["revision"].startswith("ef074092"))
        self.assertRegex(tc["rexglue"]["revision"], r"^[0-9a-f]{40}$")
        if (ROOT / ".git").exists():
            ls_tree = subprocess.run(
                ["git", "ls-tree", "HEAD", tc["rexglue"]["submodule_path"]],
                cwd=ROOT, capture_output=True, text=True, check=True,
            ).stdout.split()
            self.assertEqual(ls_tree[2], tc["rexglue"]["revision"])

    def test_cmake_presets_and_linux_toolchains(self):
        presets = json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
        by_name = {p["name"]: p for p in presets["configurePresets"]}
        for required in (
            "windows-base", "linux-base", "linux-arm64-base", "mac-base", "mac-arm64-base",
            "win-amd64-release", "win-amd64-v3", "win-amd64-fma", "win-amd64-abipoison",
            "linux-amd64-release", "linux-amd64-v3", "linux-arm64-release",
            "mac-arm64-release", "android-arm64-release",
        ):
            self.assertIn(required, by_name, f"missing configure preset: {required}")
        self.assertEqual(
            by_name["linux-base"]["toolchainFile"],
            "${sourceDir}/cmake/toolchains/linux-x86_64-sniper.cmake",
        )
        self.assertEqual(
            by_name["linux-arm64-base"]["toolchainFile"],
            "${sourceDir}/cmake/toolchains/linux-aarch64-steamrt4.cmake",
        )
        self.assertNotIn("inherits", by_name["linux-arm64-base"])
        self.assertTrue((ROOT / "cmake/toolchains/linux-x86_64-sniper.cmake").is_file())
        self.assertTrue((ROOT / "cmake/toolchains/linux-aarch64-steamrt4.cmake").is_file())
        self.assertTrue((ROOT / "cmake/LavenderShiftKitPackages.cmake").is_file())

    @unittest.skipUnless(find_cmake(), "needs CMake")
    def test_kit_packages_module_overrides_sysroot_cache(self):
        module_path = ROOT / "cmake/LavenderShiftKitPackages.cmake"
        with tempfile.TemporaryDirectory(prefix="lavender-kit-") as folder:
            kit = pathlib.Path(folder) / "kit"
            for config in (
                "lib/cmake/SDL3/SDL3Config.cmake",
                "lib/cmake/SDL3/SDL3ConfigVersion.cmake",
                "lib/cmake/fmt/fmt-config.cmake",
                "share/cmake/VulkanHeaders/VulkanHeadersConfig.cmake",
            ):
                (kit / config).parent.mkdir(parents=True, exist_ok=True)
                (kit / config).write_text("", encoding="utf-8")
            script = pathlib.Path(folder) / "probe.cmake"
            script.write_text(
                f'include("{module_path.as_posix()}")\n'
                'set(SDL3_DIR "/sysroot/usr/lib/cmake/SDL3" CACHE PATH "")\n'
                f'lavender_shift_use_kit_packages("{kit.as_posix()}")\n'
                'foreach(name SDL3 SDL3ConfigVersion fmt VulkanHeaders)\n'
                '  message("${name}=${${name}_DIR}")\n'
                'endforeach()\n',
                encoding="utf-8",
            )
            result = subprocess.run(
                [find_cmake(), "-P", str(script)],
                capture_output=True, text=True, check=True,
            )
        lines = dict(line.split("=", 1) for line in result.stderr.splitlines() if "=" in line)
        self.assertEqual(lines["SDL3"], f"{kit.as_posix()}/lib/cmake/SDL3")
        self.assertEqual(lines["fmt"], f"{kit.as_posix()}/lib/cmake/fmt")
        self.assertEqual(lines["VulkanHeaders"], f"{kit.as_posix()}/share/cmake/VulkanHeaders")
        self.assertEqual(lines["SDL3ConfigVersion"], "")


class ReleaseScriptsContractTests(unittest.TestCase):
    def test_verify_release_tag_positive_and_negative_controls(self):
        verifier = load_module("verify_release_tag", ROOT / "tools/verify-release-tag.py")
        with tempfile.TemporaryDirectory(prefix="lavender-tag-") as folder:
            repo = pathlib.Path(folder)
            (repo / "config").mkdir()
            (repo / "config/release.json").write_text(
                json.dumps({"version": "1.2.3-rc1", "channel": "preview", "release_kind": "binary"}),
                encoding="utf-8",
            )
            subprocess.run(["git", "init", "-b", "main"], cwd=repo, check=True, capture_output=True)
            subprocess.run(["git", "config", "user.email", "ci@example.invalid"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.name", "CI"], cwd=repo, check=True)
            subprocess.run(["git", "add", "."], cwd=repo, check=True)
            subprocess.run(["git", "commit", "-m", "init"], cwd=repo, check=True, capture_output=True)

            ok = verifier.verify(repo, "v1.2.3-rc1", "refs/heads/main")
            self.assertEqual(ok["schema"], "lavender-shift.release-tag-verification.v1")
            self.assertEqual(ok["expected_tag"], "v1.2.3-rc1")
            self.assertTrue(ok["main_contains_head"])

            with self.assertRaisesRegex(ValueError, "does not match"):
                verifier.verify(repo, "v9.9.9", "refs/heads/main")

            # Unmerged branch commit must fail ancestry check.
            subprocess.run(["git", "checkout", "-b", "unmerged"], cwd=repo, check=True, capture_output=True)
            (repo / "extra.txt").write_text("x", encoding="utf-8")
            subprocess.run(["git", "add", "extra.txt"], cwd=repo, check=True)
            subprocess.run(["git", "commit", "-m", "unmerged"], cwd=repo, check=True, capture_output=True)
            with self.assertRaisesRegex(ValueError, "not contained"):
                verifier.verify(repo, "v1.2.3-rc1", "refs/heads/main")

            # Invalid version must fail.
            (repo / "config/release.json").write_text(json.dumps({"version": "not-semver"}), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "invalid version"):
                verifier.verify(repo, "vnot-semver", "refs/heads/main")

    def test_check_launcher_passes_with_negative_controls(self):
        checker = load_module("check_launcher", ROOT / "tools/check-launcher.py")
        self.assertEqual(checker.run_negative_controls(), [])
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/check-launcher.py"), "--skip-launcher-cs"],
            cwd=ROOT, capture_output=True, text=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("check-launcher: OK", result.stdout)

    def test_package_launcher_py_linux_packaging_and_forbidden_guards(self):
        packager = load_module("package_launcher", ROOT / "tools/package-launcher.py")
        for rel in packager.CONFIG_FILES:
            self.assertTrue((ROOT / rel).is_file(), f"missing config file: {rel}")
        self.assertIn("libshift_forzatech_render.so", packager.required_runtime_names("linux-x64"))
        self.assertIn("libshift_forzatech_audio.so", packager.required_runtime_names("linux-x64"))
        self.assertIn("libshift_forzatech_render.dylib", packager.required_runtime_names("osx-arm64"))
        self.assertIn("libshift_forzatech_audio.dylib", packager.required_runtime_names("osx-arm64"))

        with tempfile.TemporaryDirectory(prefix="lavender-pkg-") as folder:
            base = pathlib.Path(folder)
            runtime_dir = base / "runtime"
            published_dir = base / "published"
            out_dir = base / "out"
            runtime_dir.mkdir()
            published_dir.mkdir()
            out_dir.mkdir()

            (published_dir / "LavenderShiftLauncher").write_bytes(b"launcher-bin")
            for name in packager.required_runtime_names("linux-x64"):
                (runtime_dir / name).write_bytes(f"fake-{name}".encode("utf-8"))
            (runtime_dir / "librexruntime.so").write_bytes(b"fake-rexruntime")
            (runtime_dir / "librexgpu-fh1.so").write_bytes(b"fake-rexgpu")

            archive_path = packager.package_linux(
                "1.0.0-rc1", runtime_dir, published=published_dir, runtime="linux-x64", output_dir=out_dir
            )
            self.assertTrue(archive_path.is_file())
            sha_path = archive_path.with_name(archive_path.name + ".sha256")
            self.assertTrue(sha_path.is_file())
            expected_digest = hashlib.sha256(archive_path.read_bytes()).hexdigest()
            self.assertEqual(sha_path.read_text(encoding="utf-8").strip(), f"{expected_digest}  {archive_path.name}")

            with tarfile.open(archive_path, "r:gz") as tf:
                names = set(tf.getnames())
            for expected in (
                "LavenderShift/LavenderShiftLauncher",
                "LavenderShift/recomplauncher.json",
                "LavenderShift/portable.txt",
                "LavenderShift/config/release.json",
                "LavenderShift/config/release-provenance.json",
                "LavenderShift/config/supported-dumps.json",
                "LavenderShift/config/supported-title-updates.json",
                "LavenderShift/config/supported-dlc.json",
                "LavenderShift/config/aot-pipelines.json",
                "LavenderShift/bin/lavender_shift",
                "LavenderShift/bin/lavender_shift_archive_extract",
                "LavenderShift/bin/libshift_forzatech_render.so",
                "LavenderShift/bin/libshift_forzatech_audio.so",
                "LavenderShift/bin/librexruntime.so",
                "LavenderShift/bin/librexgpu-fh1.so",
                "LavenderShift/bin/gamecontrollerdb.txt",
            ):
                self.assertIn(expected, names)

            # Negative controls on validate_stage: forbidden files and directories must raise SystemExit.
            for bad_file in ("game.iso", "default.xex", "default.xexp", "syms.pdb", "lavender-shift-source.zip"):
                bad_stage = base / f"bad-{bad_file}"
                bad_stage.mkdir()
                (bad_stage / bad_file).write_bytes(b"bad")
                with self.assertRaises(SystemExit):
                    packager.validate_stage(bad_stage)
            for bad_dir in ("data", ".local"):
                bad_stage = base / f"bad-dir-{bad_dir}"
                (bad_stage / bad_dir).mkdir(parents=True)
                with self.assertRaises(SystemExit):
                    packager.validate_stage(bad_stage)

    def test_workflows_and_github_templates(self):
        ci = (ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        for token in (
            "generate-fh2-symbols.py --check",
            "check-findings.py",
            "check-markdown-links.py",
            "check-launcher.py",
            "ci-host-tests.ps1",
            "linux-arm64:",
            "ubuntu-24.04-arm",
            "cmake --preset linux-arm64-release",
            "android:",
            "cmake --preset android-arm64-release",
            "rexruntime rexgpu-fh1",
        ):
            self.assertIn(token, ci)

        rel = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
        for token in (
            "release-windows:",
            "release-linux:",
            "release-macos:",
            "publish-release:",
            "verify-release-tag.py",
            "package-launcher.ps1",
            "package-launcher.py",
            "LavenderShift-Launcher.zip.sha256",
            "preview) arguments+=(--prerelease) ;;",
            "stable) ;;",
        ):
            self.assertIn(token, rel)

        pr_tpl = (ROOT / ".github/PULL_REQUEST_TEMPLATE.md").read_text(encoding="utf-8")
        self.assertIn("check-repository-boundary.ps1", pr_tpl)

        crash_tpl = (ROOT / ".github/ISSUE_TEMPLATE/crash.yml").read_text(encoding="utf-8")
        self.assertIn("lscrash-v1-", crash_tpl)
        self.assertIn("LavenderShift-lscrash", crash_tpl)


if __name__ == "__main__":
    unittest.main()
