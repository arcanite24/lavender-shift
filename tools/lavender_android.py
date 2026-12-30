"""Lavender Shift for Android, driven from the player's PC (docs/ANDROID.md).

Synced with Pinyon Shift's Android v2 pipeline (tools/pinyon_android.py). The
package holds the game translated from the player's own disc, so, like
lavender_shift.exe, it is built on their PC and installed on their own device;
it is never published. The extracted game files travel from the PC to the
device over adb or via the console launcher's Wi-Fi / standalone importer.

  lavender_android.py doctor [--install [--accept-licenses]]
                                            check (and fetch) what a build needs
  lavender_android.py bootstrap [--accept-licenses]
                                            install pinned JDK 17 + cmdline-tools
  lavender_android.py build [--debuggable]  cross-compile and package the APK
  lavender_android.py package [--debuggable]
                                            package already built libraries
  lavender_android.py shell --output FILE   the prebuilt APK shell a release attaches
  lavender_android.py install               adb install -r the package
  lavender_android.py push-data [--device-root DIR]
                                            copy the extracted game to the device
  lavender_android.py push-driver ZIP [--name NAME]
                                            an adrenotools driver into user/drivers
  lavender_android.py run [--null-gpu] [--wait] [-- args]
                                            start the game (args are game flags)
  lavender_android.py pull-logs [--output DIR]
                                            copy logs, crashes and logcat back
  lavender_android.py stop                  stop the game

A release pins a prebuilt APK shell (ShiftGlue built for Android, the
adrenotools hooks, and the app's linked resources and classes.dex). With it
the PC compiles only the game's code (libmain.so and the facades) and needs
just the NDK, which doctor --install downloads from Google with platform-tools
(adb): no JDK, no SDK manager. Without a shell (a checkout) it needs the
Android SDK's build-tools and platform pinned in config/android-toolchain.json
and JDK 17 or newer too (provisionable via `bootstrap`). Either way the game
must be built on this PC first (tools/build.ps1), whose translated code and
generator it reuses. Every command takes --serial for adb.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import time
import urllib.request
import zipfile
from datetime import datetime, timezone
from pathlib import Path

# The launcher's Python is the embeddable build, whose path holds only its
# own folder: the script's folder is added for apk_sign.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import apk_sign  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == "nt"
CONFIG = json.loads((ROOT / "config" / "android-toolchain.json").read_text(encoding="utf-8"))
PACKAGE = CONFIG["package"]
ACTIVITY = CONFIG["activity"]
WORK = ROOT / ".local" / "android"
DOWNLOADS = ROOT / ".local" / "downloads"
# Where bootstrap / doctor --install unpack the pinned command-line tools and
# Temurin JDK 17 when the PC has no Android SDK or JDK of its own.
BOOTSTRAP = CONFIG["bootstrap"]
LOCAL_SDK = ROOT / BOOTSTRAP["android_sdk_path"]
LOCAL_JDK = ROOT / BOOTSTRAP["jdk"]["install_path"]
# The release's prebuilt APK shell, unpacked (install_shell).
SHELL = WORK / "shell"
# As the SDK compiles inside the game's Android build (android-base preset,
# cmake/rexglue.cmake): the shell's libraries must match the game's headers.
SHELL_FLAGS = "-ffp-contract=off -march=armv8.2-a -DREX_PHYSICAL_HEAP_4K_PAGES=1"
SHELL_LDFLAGS = "-Wl,-z,max-page-size=16384 -Wl,-Bsymbolic-functions"
# The runtime libraries the shell carries; libmain.so and the facades are
# built on the PC.
SHELL_LIBRARIES = ("librexruntime.so", "librexgpu-fh1.so")
# The SDK files the game compiles against, as tools/build-shiftglue-kit.ps1
# mirrors them for Windows.
KIT_SOURCES = (("thirdparty/crypto", "sha256.*"), ("thirdparty/imgui", "*.h"),
               ("thirdparty/renderdoc", "*.h"), ("thirdparty/tomlplusplus/include", "**/*"),
               (".", "LICENSE*"))
NATIVE_LIBRARIES = (
    "librexruntime.so",
    "librexgpu-fh1.so",
    "liblavender_shift_SpeechFacade_default.so",
    "liblavender_shift_XMediaFacade_default.so",
    "libmain.so",
)
# AMD's FidelityFX library for FSR 2 and 3, built from source by ShiftGlue's
# thirdparty/fidelityfx-vk when present; the game loads it by name.
FIDELITYFX_LIBRARY = "libamd_fidelityfx_vk.so"
# Shift Engine native ForzaTech renderer & audio libraries, loaded via dlopen
# from the APK's native library folder when packaged.
FORZATECH_LIBRARIES = (
    "libshift_forzatech_render.so",
    "libshift_forzatech_audio.so",
)
# libadrenotools' hooks: nothing links them; the driver loader opens them
# from the native library folder for a custom GPU driver.
ADRENOTOOLS_HOOKS = (
    "libhook_impl.so",
    "libmain_hook.so",
    "libfile_redirect_hook.so",
    "libgsl_alloc_hook.so",
)
# GPU drivers packaged as assets/drivers/<name>, which the activity installs
# into user/drivers and android_gpu_driver "auto" picks by GPU: binaries from
# .local/android/drivers/<name> (downloaded when pinned in config), notices
# from android/drivers/<name>.
BUNDLED_DRIVERS = ["turnip-shift-v1", "turnip-gen8-v37"]
AOT_PIPELINES = "4D530AA4.fbo.aot.xpso"

# doctor's exit status when the missing packages can be installed without
# Java (the shell is ready and this host has direct downloads).
NO_JAVA_NEEDED = 3
TRANSIENT_ATTEMPTS = 3


class AndroidError(RuntimeError):
    pass


def _exe(name: str) -> str:
    return name + (".exe" if WINDOWS else "")


def _script(name: str) -> str:
    return name + (".bat" if WINDOWS else "")


def sdk_root() -> Path:
    candidates = [os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT")]
    if WINDOWS and os.environ.get("LOCALAPPDATA"):
        candidates.append(str(Path(os.environ["LOCALAPPDATA"]) / "Android" / "Sdk"))
    home = Path.home()
    candidates += [str(home / "Library" / "Android" / "sdk"), str(home / "Android" / "Sdk"),
                   str(LOCAL_SDK)]
    for candidate in candidates:
        if candidate and (Path(candidate) / "platform-tools").is_dir():
            return Path(candidate)
    # An SDK with only the command-line tools yet, which doctor --install
    # completes.
    for candidate in candidates:
        if candidate and (Path(candidate) / "cmdline-tools" / "latest" / "bin").is_dir():
            return Path(candidate)
    # None yet: doctor --install / bootstrap puts the SDK here.
    return LOCAL_SDK


def jdk_major(javac: Path | str) -> int | None:
    """The major version a javac reports ("javac 17.0.20", or "javac 1.8.0_411"
    for Java 8), or None when it cannot be run."""
    try:
        completed = subprocess.run([str(javac), "-version"], capture_output=True, text=True,
                                   timeout=60)
    except (OSError, subprocess.SubprocessError):
        return None
    match = re.search(r"javac\s+(?:1\.)?(\d+)", completed.stdout + completed.stderr)
    return int(match.group(1)) if match else None


def _usable_jdk(home: Path) -> bool:
    """A JDK folder with javac and keytool of at least the pinned major
    version. sdkmanager refuses Java older than 17, and the Oracle "javapath"
    shim on PATH has javac but no keytool."""
    return ((home / "bin" / _exe("javac")).is_file() and (home / "bin" / _exe("keytool")).is_file()
            and (jdk_major(home / "bin" / _exe("javac")) or 0) >= CONFIG["jdk_major"])


def java_home() -> Path | None:
    """JAVA_HOME when it is a usable JDK, else the bootstrapped JDK."""
    if os.environ.get("JAVA_HOME") and _usable_jdk(Path(os.environ["JAVA_HOME"])):
        return Path(os.environ["JAVA_HOME"])
    if _usable_jdk(LOCAL_JDK):
        return LOCAL_JDK
    return None


def rexsdk_dir() -> Path:
    """The ShiftGlue SDK the game builds against."""
    if os.environ.get("LAVENDER_REXSDK_DIR"):
        return Path(os.environ["LAVENDER_REXSDK_DIR"])
    submodule = ROOT / "thirdparty" / "shiftglue-sdk"
    if (submodule / "CMakeLists.txt").is_file():
        return submodule
    return ROOT / ".local" / "rexglue"


def shift_engine_dir() -> Path | None:
    """Locate the sibling shift-engine checkout providing Native ForzaTech."""
    env = os.environ.get("LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR")
    candidates = [Path(env)] if env else []
    candidates.append(ROOT.parent / "shift-engine")
    for candidate in candidates:
        if (candidate / "libs" / "forzatech_render" / "include" / "shift"
                / "forzatech_render_api.h").is_file():
            return candidate.resolve()
    return None


def _pinned_tool(name: str) -> Path | None:
    """CMake, Ninja, Python or Git from the PC build's pinned toolchain."""
    try:
        config = json.loads((ROOT / "config" / "release-toolchain.json").read_text(encoding="utf-8"))
        if WINDOWS or name not in ("cmake", "ninja"):
            entry = config[name]
        else:
            host = "linux-x86_64"
            if platform.system() == "Darwin":
                host = "macos-x86_64" if platform.machine().lower() in ("x86_64", "amd64") else "macos-arm64"
            entry = config.get("posix", {}).get(host, {}).get(name) or config[name]
    except (OSError, KeyError, json.JSONDecodeError):
        return None
    path = ROOT / entry["install_path"] / entry["executable"]
    return path if path.is_file() else None


def pinned_git() -> Path | None:
    """The MinGit the PC build provisions (config/release-toolchain.json)."""
    return _pinned_tool("git")


def with_git(environment: dict) -> dict:
    """The environment with a Git on PATH (CMake FetchContent needs git)."""
    if shutil.which("git", path=environment.get("PATH")):
        return environment
    git = pinned_git()
    if not git:
        return environment
    return dict(environment, PATH=str(git.parent) + os.pathsep + environment.get("PATH", ""))


class Tools:
    def __init__(self) -> None:
        self.sdk = sdk_root()
        pins = CONFIG["android_sdk"]
        self.ndk = self.sdk / "ndk" / pins["ndk"]
        self.build_tools = self.sdk / "build-tools" / pins["build_tools"]
        self.android_jar = self.sdk / "platforms" / pins["platform"] / "android.jar"
        self.adb = self.sdk / "platform-tools" / _exe("adb")
        self.aapt2 = self.build_tools / _exe("aapt2")
        self.d8 = self.build_tools / _script("d8")
        # Prefer the pinned command-line tools when bootstrapped so a broken
        # system sdkmanager shim never interferes.
        pinned = LOCAL_SDK / "cmdline-tools" / "latest" / "bin" / _script("sdkmanager")
        self.sdkmanager = pinned if pinned.is_file() else \
            self.sdk / "cmdline-tools" / "latest" / "bin" / _script("sdkmanager")
        self.java_home = java_home()
        java_bin = self.java_home / "bin" if self.java_home else None
        self.javac = self._find(java_bin, "javac")
        self.keytool = self._find(java_bin, "keytool")
        if not java_bin and self.javac and (jdk_major(self.javac) or 0) < CONFIG["jdk_major"]:
            self.javac = self.keytool = None
        host = "windows-x86_64" if WINDOWS else f"{platform.system().lower()}-x86_64"
        prebuilt = self.ndk / "toolchains" / "llvm" / "prebuilt" / host
        self.llvm_bin = prebuilt / "bin"
        self.strip = self.llvm_bin / _exe("llvm-strip")
        self.libcxx = prebuilt / "sysroot" / "usr" / "lib" / "aarch64-linux-android" / "libc++_shared.so"
        local_cmake = _pinned_tool("cmake")
        self.cmake = local_cmake or (Path(shutil.which("cmake")) if shutil.which("cmake") else None)
        self.ninja = _pinned_tool("ninja") or self._ninja()
        self.python = _pinned_tool("python") or Path(sys.executable)

    @staticmethod
    def _find(directory: Path | None, name: str) -> Path | None:
        if directory and (directory / _exe(name)).is_file():
            return directory / _exe(name)
        found = shutil.which(name)
        return Path(found) if found else None

    @staticmethod
    def _ninja() -> Path | None:
        found = shutil.which("ninja")
        if found:
            return Path(found)
        if WINDOWS:
            vswhere = (Path(os.environ.get("ProgramFiles(x86)", "")) / "Microsoft Visual Studio"
                       / "Installer" / "vswhere.exe")
            if vswhere.is_file():
                vs = subprocess.run([str(vswhere), "-products", "*", "-latest", "-property",
                                     "installationPath"], capture_output=True, text=True)
                ninja = (Path(vs.stdout.strip()) / "Common7" / "IDE" / "CommonExtensions"
                         / "Microsoft" / "CMake" / "Ninja" / "ninja.exe")
                if ninja.is_file():
                    return ninja
        return None

    def missing(self, shell: bool = False) -> list[str]:
        """What a build still needs; with the prebuilt shell only the NDK,
        CMake and Ninja (and adb to install)."""
        required = {
            "NDK " + CONFIG["android_sdk"]["ndk"]: self.ndk / "build" / "cmake" / "android.toolchain.cmake",
            "platform-tools (adb)": self.adb,
            "CMake": self.cmake,
            "Ninja": self.ninja,
        }
        if not shell:
            required.update({
                "build-tools " + CONFIG["android_sdk"]["build_tools"]: self.aapt2,
                CONFIG["android_sdk"]["platform"]: self.android_jar,
                f"JDK {CONFIG['jdk_major']} or newer (javac)": self.javac,
            })
        return [name for name, path in required.items() if not path or not Path(path).exists()]


def run(command: list, **kwargs) -> subprocess.CompletedProcess:
    completed = subprocess.run([str(part) for part in command], **kwargs)
    if completed.returncode:
        raise AndroidError(f"{Path(str(command[0])).name} failed ({completed.returncode})")
    return completed


def adb(tools: Tools, args: argparse.Namespace, *command, **kwargs):
    prefix = [tools.adb] + (["-s", args.serial] if args.serial else [])
    return run(prefix + list(command), **kwargs)


def adb_output(tools: Tools, args: argparse.Namespace, command: str) -> str:
    prefix = [str(tools.adb)] + (["-s", args.serial] if args.serial else [])
    return subprocess.run(prefix + ["shell", command], capture_output=True, text=True).stdout.strip()


def device_root(tools: Tools, args: argparse.Namespace) -> str:
    """The app's external files folder the game goes in: --device-root, else
    the first one (internal storage, then SD cards) that already holds the
    game, else internal storage. The activity looks in the same order."""
    if getattr(args, "device_root", None):
        return args.device_root.rstrip("/")
    roots = [f"/sdcard/Android/data/{PACKAGE}/files"] + [
        f"/storage/{volume}/Android/data/{PACKAGE}/files"
        for volume in adb_output(tools, args, "ls /storage").split()
        if volume not in ("emulated", "self")]
    for root in roots:
        if adb_output(tools, args, f"[ -f '{root}/game/disc/default.xex' ] && echo yes") == "yes":
            return root
    return roots[0]


def share_with_app(tools: Tools, args: argparse.Namespace, *remote: str) -> None:
    """What adb pushes into the app's folder belongs to the shell user; the
    app's folder is closed to other apps, so opening these to everyone
    reaches the app alone."""
    for path in remote:
        adb(tools, args, "shell", f"find '{path}' -user shell -exec chmod a+rwX {{}} +")


def build_directory() -> Path:
    return ROOT / "out" / "build" / CONFIG["configure_preset"]


def _version() -> tuple[str, int]:
    """The release's version: config/release.json first, then the launcher
    project's <Version>, then LAVENDER_SHIFT_VERSION."""
    release_json = ROOT / "config" / "release.json"
    project = ROOT / "launcher" / "LavenderShift.Launcher" / "LavenderShift.Launcher.csproj"
    if release_json.is_file():
        name = str(json.loads(release_json.read_text(encoding="utf-8"))["version"]).strip()
    elif project.is_file():
        text = project.read_text(encoding="utf-8")
        name = text.split("<Version>", 1)[1].split("</Version>", 1)[0].strip()
    elif os.environ.get("LAVENDER_SHIFT_VERSION"):
        name = os.environ["LAVENDER_SHIFT_VERSION"]
    else:
        raise AndroidError("no release version (run from the launcher, or set "
                           "LAVENDER_SHIFT_VERSION)")
    major, minor, patch = (int(part) for part in name.split("-")[0].split(".")[:3])
    return name, major * 10000 + minor * 100 + patch


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest().upper()


def download(entry: dict, label: str) -> Path:
    """A pinned download into .local/downloads, checked by SHA-256. A file
    already there with the right hash is reused; a url may be a local path
    (a release asset staged for testing)."""
    DOWNLOADS.mkdir(parents=True, exist_ok=True)
    url = entry["url"]
    name = url.replace("\\", "/").rsplit("/", 1)[1].replace("%2B", "+")
    target = DOWNLOADS / name
    want = entry["sha256"].upper()
    if target.is_file() and _sha256(target) == want:
        return target
    local = Path(url)
    if "://" not in url and local.is_file():
        shutil.copy2(local, target)
    else:
        partial = target.with_name(target.name + ".partial")
        request = urllib.request.Request(url, headers={"User-Agent": "lavender-shift-setup"})
        for attempt in range(1, 4):
            try:
                with urllib.request.urlopen(request, timeout=60) as response, \
                        partial.open("wb") as stream:
                    total = int(response.headers.get("Content-Length") or 0)
                    done, last = 0, 0.0
                    while block := response.read(1 << 20):
                        stream.write(block)
                        done += len(block)
                        if total and time.monotonic() - last > 5:
                            last = time.monotonic()
                            print(f"Downloading {label}: {done >> 20} of {total >> 20} MB",
                                  flush=True)
                break
            except OSError as error:
                if attempt == 3:
                    raise AndroidError(f"downloading {label} from {url} failed ({error}); "
                                       "try again, or another network") from error
                print(f"downloading {label} failed ({error}); retrying", flush=True)
                time.sleep(5 * attempt)
        partial.replace(target)
    if _sha256(target) != want:
        target.unlink()
        raise AndroidError(f"{label} from {url} does not match its pinned SHA-256")
    return target


def unpack(archive: Path, install: Path) -> None:
    """Unpacks into install, dropping the archive's single top folder."""
    staging = install.with_name(install.name + ".staging")
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)
    if archive.name.endswith(".zip"):
        prefix = "\\\\?\\" if WINDOWS else ""  # NDK paths pass 260 characters
        with zipfile.ZipFile(archive) as zipped:
            zipped.extractall(prefix + str(staging.resolve()))
    else:
        import tarfile
        with tarfile.open(archive) as tarred:
            tarred.extractall(staging, filter="data")
    entries = list(staging.iterdir())
    source = entries[0] if len(entries) == 1 and entries[0].is_dir() else staging
    if install.exists():
        shutil.rmtree(install)
    install.parent.mkdir(parents=True, exist_ok=True)
    source.rename(install)
    if staging.exists():
        shutil.rmtree(staging)


def direct_downloads() -> dict | None:
    """The pinned NDK and platform-tools archives for this host, the ones
    sdkmanager would fetch from the same place."""
    host = "windows" if WINDOWS else ("linux" if platform.system() == "Linux" else None)
    direct = CONFIG.get("direct", {})
    if host and all(host in direct.get(name, {}) for name in ("ndk", "platform_tools")):
        return {name: direct[name][host] for name in ("ndk", "platform_tools")}
    return None


def install_direct(tools: Tools, args: argparse.Namespace) -> None:
    if not args.accept_licenses:
        raise AndroidError("the Android SDK license was not accepted: run "
                           "lavender_android.py doctor --install --accept-licenses")
    targets = {"ndk": (tools.ndk, tools.ndk / "build" / "cmake" / "android.toolchain.cmake"),
               "platform_tools": (tools.sdk / "platform-tools", tools.adb)}
    for name, entry in direct_downloads().items():
        install, have = targets[name]
        if have.is_file():
            continue
        label = "the Android NDK" if name == "ndk" else "Android platform-tools"
        print(f"Downloading {label} ({entry['bytes'] // 1_000_000} MB)", flush=True)
        archive = download(entry, label)
        print(f"Unpacking {label}", flush=True)
        unpack(archive, install)
        archive.unlink()


def bootstrap_jdk() -> Path:
    """Install the pinned Temurin JDK 17 into .local/toolchain when no usable
    JDK is installed."""
    existing = java_home()
    if existing:
        return existing
    if not WINDOWS:
        raise AndroidError("automatic JDK bootstrap is configured for Windows; "
                           "install JDK 17+ and set JAVA_HOME")
    entry = BOOTSTRAP["jdk"]
    print(f"Downloading Temurin JDK {entry['version']} ({entry['bytes'] // 1_000_000} MB)", flush=True)
    archive = download(entry, f"Temurin JDK {entry['version']}")
    print(f"Unpacking Temurin JDK {entry['version']}", flush=True)
    unpack(archive, LOCAL_JDK)
    archive.unlink()
    if not _usable_jdk(LOCAL_JDK):
        raise AndroidError(f"bootstrapped JDK in {LOCAL_JDK} is missing javac or keytool")
    return LOCAL_JDK


def bootstrap_cmdline_tools() -> Path:
    """Install the pinned Android SDK command-line tools into
    .local/toolchain/android-sdk/cmdline-tools/latest."""
    target = LOCAL_SDK / "cmdline-tools" / "latest"
    sdkmanager = target / "bin" / _script("sdkmanager")
    if sdkmanager.is_file():
        return sdkmanager
    if not WINDOWS:
        raise AndroidError("automatic cmdline-tools bootstrap is configured for Windows; "
                           "install Android SDK command-line tools manually")
    entry = BOOTSTRAP["cmdline_tools"]
    print(f"Downloading Android command-line tools ({entry['bytes'] // 1_000_000} MB)", flush=True)
    archive = download(entry, "Android command-line tools")
    print("Unpacking Android command-line tools", flush=True)
    unpack(archive, target)
    archive.unlink()
    if not sdkmanager.is_file():
        raise AndroidError(f"sdkmanager not found after unpacking into {target}")
    return sdkmanager


def bootstrap(args: argparse.Namespace) -> int:
    """Provision the pinned Temurin JDK 17 and Android command-line tools from
    config/android-toolchain.json["bootstrap"]."""
    jdk = bootstrap_jdk()
    sdkmanager = bootstrap_cmdline_tools()
    print(json.dumps({"jdk": str(jdk), "sdkmanager": str(sdkmanager), "sdk": str(sdk_root())}))
    if getattr(args, "install_packages", False):
        tools = Tools()
        environment = dict(os.environ, JAVA_HOME=str(jdk))
        sdkmanager_install(tools, args, environment)
    return 0


def sdkmanager_install(tools: Tools, args: argparse.Namespace, environment: dict | None = None,
                       sleep=time.sleep) -> None:
    """Install the pinned SDK packages with retries for transient network
    errors. Stops immediately on old Java or unaccepted licenses."""
    if not tools.sdkmanager.is_file():
        raise AndroidError("the Android SDK's command-line tools are needed to install "
                           + ", ".join(CONFIG["android_sdk"]["packages"]))
    env = dict(os.environ if environment is None else environment)
    if tools.java_home and "JAVA_HOME" not in env:
        env["JAVA_HOME"] = str(tools.java_home)
    packages = CONFIG["android_sdk"]["packages"]
    command = [str(tools.sdkmanager), f"--sdk_root={tools.sdk}", "--install", *packages]
    answers = "y\n" * 16 if args.accept_licenses else None
    for attempt in range(1, TRANSIENT_ATTEMPTS + 1):
        process = subprocess.Popen(command, stdin=subprocess.PIPE if answers else None,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   text=True, errors="replace", env=env)
        if answers and process.stdin:
            try:
                process.stdin.write(answers)
                process.stdin.close()
            except OSError:
                pass
        output = []
        assert process.stdout is not None
        for line in process.stdout:
            print(line, end="", flush=True)
            output.append(line)
        code = process.wait()
        if code == 0:
            return
        text = "".join(output)
        if "Java version" in text and "required" in text:
            raise AndroidError("sdkmanager needs Java 17 or newer, and found an older one on PATH "
                               "(JAVA_HOME is " + str(env.get("JAVA_HOME", "not set")) + ")")
        if "licenses have not been accepted" in text.lower() or "accept the license" in text.lower():
            raise AndroidError("the Android SDK license was not accepted: run "
                               "lavender_android.py doctor --install --accept-licenses")
        if attempt == TRANSIENT_ATTEMPTS:
            raise AndroidError(
                f"sdkmanager failed ({code}) installing {', '.join(packages)} after "
                f"{attempt} attempts")
        delay = 10 * attempt
        print(f"sdkmanager failed ({code}); retrying in {delay} seconds "
              f"(attempt {attempt + 1} of {TRANSIENT_ATTEMPTS}).", flush=True)
        sleep(delay)


def doctor(args: argparse.Namespace) -> int:
    tools = Tools()
    # The shell holds no Android SDK files (the C++ runtime comes from the
    # NDK), so it is fetched before any license is accepted.
    shell = install_shell()
    missing = tools.missing(shell=shell is not None)
    if shell and direct_downloads() and missing and not args.install:
        print("missing: " + ", ".join(missing) + " (no Java needed)", file=sys.stderr)
        return NO_JAVA_NEEDED
    if missing and args.install:
        if direct_downloads():
            install_direct(tools, args)
            tools = Tools()
            missing = tools.missing(shell=shell is not None)
        if missing and not shell:
            if WINDOWS:
                if not tools.javac:
                    bootstrap_jdk()
                if not tools.sdkmanager.is_file():
                    bootstrap_cmdline_tools()
                tools = Tools()
            environment = dict(os.environ)
            if tools.java_home:
                environment["JAVA_HOME"] = str(tools.java_home)
            sdkmanager_install(tools, args, environment)
            tools = Tools()
            missing = tools.missing()
    for line in (f"sdk: {tools.sdk}", f"ndk: {tools.ndk}", f"shell: {shell}",
                 f"build-tools: {tools.build_tools}", f"javac: {tools.javac}",
                 f"cmake: {tools.cmake}", f"ninja: {tools.ninja}"):
        print(line)
    if missing:
        print("missing: " + ", ".join(missing), file=sys.stderr)
        return 1
    print("ready")
    return 0


def _toolchain() -> dict:
    return json.loads((ROOT / "config" / "release-toolchain.json").read_text(encoding="utf-8"))


def shell_ready() -> Path | None:
    """The unpacked shell when it was built from the pinned ShiftGlue, the
    pinned NDK and this release's version (its manifest carries the
    version)."""
    if os.environ.get("LAVENDER_SHIFT_SOURCE_SDK") == "1":
        return None
    try:
        kit = json.loads((SHELL / "kit.json").read_text(encoding="utf-8"))
        pinned = _toolchain()["rexglue"]["revision"]
    except (OSError, ValueError, KeyError):
        return None
    if kit.get("platform") != "android-arm64" or kit.get("shiftglue_revision") != pinned \
            or kit.get("ndk") != CONFIG["android_sdk"]["ndk"] \
            or kit.get("version") != list(_version()):
        return None
    return SHELL


def install_shell() -> Path | None:
    """The release's shell (tools/apply-prebuilt-pins.py pins it), unpacked
    into .local/android/shell; None builds everything from source."""
    if shell_ready():
        return SHELL
    try:
        config = _toolchain()
        entry = config.get("android_shell", {}).get("android-arm64")
        if not entry or entry.get("revision") != config["rexglue"]["revision"]:
            return None
        print("Downloading the prebuilt Android shell", flush=True)
        archive = download(entry, "the Android shell")
        unpack(archive, SHELL)
        archive.unlink()
    except Exception as error:  # noqa: BLE001 - any failure falls back to source
        print(f"warning: the prebuilt Android shell could not be installed ({error}); "
              "building everything from source")
        return None
    return shell_ready()


def host_generator() -> Path | None:
    """The generator the PC build uses: the kit's or the source tree's."""
    suffix = ".exe" if WINDOWS else ""
    kit = ROOT / ".local" / "shiftglue-kit" / "bin" / f"rexglue{suffix}"
    if kit.is_file():
        return kit
    host = "win" if WINDOWS else ("mac" if platform.system() == "Darwin" else "linux")
    arch = "amd64" if platform.machine().lower() in ("amd64", "x86_64") else "arm64"
    source = rexsdk_dir() / "out" / f"{host}-{arch}" / "Release" / f"rexglue{suffix}"
    return source if source.is_file() else None


def _cached(directory: Path, name: str) -> str | None:
    try:
        for line in (directory / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
            if line.startswith(name + ":"):
                return line.split("=", 1)[1]
    except OSError:
        pass
    return None


def configured(directory: Path) -> bool:
    """A configure that failed or was stopped leaves CMakeCache.txt without
    build.ninja, and every later build would fail to load it."""
    return (directory / "CMakeCache.txt").is_file() and (directory / "build.ninja").is_file()


def build_fidelityfx(tools: Tools, args: argparse.Namespace, environment: dict) -> None:
    """Build FidelityFX VK for Android ARM64 when bundled in ShiftGlue."""
    source = rexsdk_dir() / "thirdparty" / "fidelityfx-vk"
    if not (source / "CMakeLists.txt").is_file():
        return
    directory = build_directory() / "fidelityfx-vk"
    if not configured(directory):
        run([tools.cmake, "-S", source, "-B", directory, "-G", "Ninja",
             f"-DCMAKE_MAKE_PROGRAM={tools.ninja}", "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_TOOLCHAIN_FILE={(tools.ndk / 'build' / 'cmake' / 'android.toolchain.cmake').as_posix()}",
             f"-DANDROID_ABI={CONFIG['abi']}", f"-DANDROID_PLATFORM=android-{CONFIG['min_sdk']}",
             "-DANDROID_STL=c++_static",
             "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384"], cwd=ROOT, env=environment)
    command = [tools.cmake, "--build", directory, "--target", "amd_fidelityfx_vk"]
    if args.jobs:
        command += ["-j", str(args.jobs)]
    run(command, cwd=ROOT, env=environment)


def build_forzatech(tools: Tools, args: argparse.Namespace, environment: dict) -> None:
    """Build Shift Engine's native ForzaTech render & audio .so libraries for Android ARM64."""
    engine = shift_engine_dir()
    if engine is None:
        return
    directory = engine / "out" / "android-arm64-forzatech"
    if not configured(directory):
        fc_args = []
        deps_root = engine / "build" / "_deps"
        if deps_root.is_dir():
            for entry in sorted(deps_root.glob("*-src")):
                if entry.is_dir():
                    dep_name = entry.name[:-4].upper()
                    fc_args.append(f"-DFETCHCONTENT_SOURCE_DIR_{dep_name}={entry.as_posix()}")
        run([tools.cmake, "-S", engine, "-B", directory, "-G", "Ninja",
             f"-DCMAKE_MAKE_PROGRAM={tools.ninja}", "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_TOOLCHAIN_FILE={(tools.ndk / 'build' / 'cmake' / 'android.toolchain.cmake').as_posix()}",
             f"-DANDROID_ABI={CONFIG['abi']}", f"-DANDROID_PLATFORM=android-{CONFIG['min_sdk']}",
             "-DANDROID_STL=c++_shared", "-DSHIFT_ANDROID_ARM64_ARCH=armv8.2-a",
             "-DSHIFT_BUILD_CARVIEW=OFF", "-DSHIFT_BUILD_LAUNCHER=OFF",
             "-DSHIFT_BUILD_TOOLS=OFF", "-DSHIFT_BUILD_TESTS=OFF",
             "-DSHIFT_BUILD_FORZATECH_RENDER=ON", "-DSHIFT_BUILD_FORZATECH_AUDIO=ON",
             *fc_args], cwd=engine, env=environment)
    command = [tools.cmake, "--build", directory, "--target",
               "shift_forzatech_render", "shift_forzatech_audio"]
    if args.jobs:
        command += ["-j", str(args.jobs)]
    run(command, cwd=engine, env=environment)


def build(args: argparse.Namespace) -> int:
    tools = Tools()
    debuggable = getattr(args, "debuggable", False)
    shell = None if debuggable else install_shell()
    missing = tools.missing(shell=shell is not None)
    if missing:
        raise AndroidError("missing " + ", ".join(missing) + " (lavender_android.py doctor --install)")
    if not (ROOT / ".local" / "generated" / "default" / "sources.cmake").is_file():
        raise AndroidError("the generated game code is missing; build the game on this PC "
                           "first (the launcher or tools/build.ps1)")
    generator = host_generator()
    if not generator:
        raise AndroidError("the PC's ReXGlue generator is missing; build the game on this PC "
                           "first (the launcher or tools/build.ps1)")
    environment = with_git(dict(os.environ, ANDROID_NDK_HOME=str(tools.ndk)))
    directory = build_directory()
    if shell:
        sdk = ["-DREXSDK_DIR=", f"-DLAVENDER_SHIFT_SHIFTGLUE_KIT={shell.as_posix()}"]
    else:
        sdk = [f"-DREXSDK_DIR={rexsdk_dir().as_posix()}",
               "-DLAVENDER_SHIFT_SHIFTGLUE_KIT="]
    # A folder configured against the other SDK, or with another NDK (the
    # cache keeps its first toolchain file), is configured again from a new
    # cache.
    toolchain = (tools.ndk / "build" / "cmake" / "android.toolchain.cmake").as_posix()
    stale = configured(directory) and (
        (_cached(directory, "LAVENDER_SHIFT_SHIFTGLUE_KIT") or "") != (shell.as_posix() if shell else "")
        or Path(_cached(directory, "CMAKE_TOOLCHAIN_FILE") or toolchain) != Path(toolchain))
    if stale:
        (directory / "CMakeCache.txt").unlink()
    if stale or not configured(directory):
        run([tools.cmake, "--preset", CONFIG["configure_preset"], *sdk,
             f"-DLAVENDER_SHIFT_HOST_CODEGEN={generator.as_posix()}",
             f"-DCMAKE_MAKE_PROGRAM={tools.ninja}", f"-DPython3_EXECUTABLE={tools.python}",
             f"-DPYTHON_EXECUTABLE={tools.python}"], cwd=ROOT, env=environment)
    targets = ["lavender_shift", "lavender_shift_SpeechFacade_default",
               "lavender_shift_XMediaFacade_default"]
    if not shell:
        # libadrenotools' hooks, which nothing links; the shell carries them.
        targets += [Path(name).stem.removeprefix("lib") for name in ADRENOTOOLS_HOOKS]
    command = [tools.cmake, "--build", directory, "--target", *targets]
    if args.jobs:
        command += ["-j", str(args.jobs)]
    run(command, cwd=ROOT, env=environment)
    if not shell:
        build_fidelityfx(tools, args, environment)
    if not getattr(args, "skip_forzatech", False):
        build_forzatech(tools, args, environment)
    return package(args, tools)


def _git(*command: str, cwd: Path = ROOT) -> str:
    git = shutil.which("git")
    if not git:
        mingit = pinned_git()
        if not mingit:
            return "unknown"
        git = str(mingit)
    try:
        completed = subprocess.run([git, *command], cwd=cwd, capture_output=True, text=True)
    except OSError:
        return "unknown"
    return completed.stdout.strip() if completed.returncode == 0 else "unknown"


def _dirty(status: str) -> str:
    return "unknown" if status == "unknown" else str(bool(status)).lower()


def _build_manifest(version_name: str, libraries: list[Path]) -> dict:
    """The provenance packaged as assets/lavender_shift_build.json.

    Keeps version, commit, and built_utc for AndroidShareContent.cs while
    adding v2 provenance metadata (created_utc, executable_sha256, ndk).
    """
    now_utc = datetime.now(timezone.utc).isoformat()
    commit = _git("rev-parse", "--short", "HEAD")
    full_commit = _git("rev-parse", "HEAD")
    sdk = rexsdk_dir()
    main = next((path for path in libraries if path.name == "libmain.so"), None)
    manifest = {
        "schema_version": 2,
        "configuration": "Release",
        "platform": "android-arm64",
        "version": version_name,
        "commit": "" if commit == "unknown" else commit,
        "built_utc": now_utc,
        "created_utc": now_utc,
        "cpu_baseline": "armv8.2-a",
        "ndk": CONFIG["android_sdk"]["ndk"],
        "min_sdk": CONFIG["min_sdk"],
        "executable": "libmain.so",
        "generated_locally": True,
        "lavender_shift_commit": full_commit,
        "lavender_shift_dirty": _dirty(_git("status", "--porcelain", "--", ".", ":!docs")),
        "rexglue_commit": _git("rev-parse", "HEAD", cwd=sdk),
        "rexglue_dirty": _dirty(_git("status", "--porcelain", cwd=sdk)),
    }
    if main is not None and main.is_file():
        manifest["executable_sha256"] = _sha256(main)
    return manifest


def build_shell(args: argparse.Namespace) -> int:
    """The prebuilt APK shell the release workflow attaches: ShiftGlue built
    for Android and installed as a kit with libadrenotools' hooks (and
    FidelityFX if present), and the app's linked manifest and resources and
    classes.dex. Needs the full toolchain, as a source build does. Nothing
    game-derived."""
    tools = Tools()
    missing = tools.missing()
    if missing:
        raise AndroidError("missing " + ", ".join(missing))
    sdk = rexsdk_dir()
    revision = _git("rev-parse", "HEAD", cwd=sdk)
    pinned = _toolchain()["rexglue"]["revision"]
    if revision != pinned:
        raise AndroidError(f"ShiftGlue is at {revision}, but the config pins {pinned}")
    work = WORK / "shell-build"
    tree, prefix = work / "build", work / "shell"
    if prefix.exists():
        shutil.rmtree(prefix)
    environment = with_git(dict(os.environ, ANDROID_NDK_HOME=str(tools.ndk), LDFLAGS=SHELL_LDFLAGS))
    flags = f"{SHELL_FLAGS} -ffile-prefix-map={sdk.as_posix()}=shiftglue"
    toolchain = (tools.ndk / "build" / "cmake" / "android.toolchain.cmake").as_posix()
    android = [f"-DCMAKE_TOOLCHAIN_FILE={toolchain}", f"-DANDROID_ABI={CONFIG['abi']}",
               f"-DANDROID_PLATFORM=android-{CONFIG['min_sdk']}"]
    jobs = ["-j", str(args.jobs)] if args.jobs else []
    run([tools.cmake, "-S", sdk, "-B", tree, "-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={tools.ninja}",
         "-DCMAKE_BUILD_TYPE=Release", *android,
         "-DANDROID_STL=c++_shared", "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384",
         f"-DCMAKE_C_FLAGS={flags}", f"-DCMAKE_CXX_FLAGS={flags}", "-DREXGLUE_ARM64_MARCH=armv8.2-a",
         "-DREXGLUE_USE_VULKAN=ON", "-DREXGLUE_ENABLE_TRACY=OFF",
         "-DREXGLUE_INSTALL_REGISTER_PACKAGE=OFF", f"-DPYTHON_EXECUTABLE={tools.python}",
         # Outputs stay in this tree, not the checkout's shared out/android-arm64.
         f"-DREXGLUE_OUTPUT_DIRECTORY={(tree / 'out').as_posix()}",
         f"-DCMAKE_INSTALL_PREFIX={prefix.as_posix()}"], cwd=ROOT, env=environment)
    run([tools.cmake, "--build", tree, "--target", "install", *jobs], cwd=ROOT, env=environment)
    hooks = [Path(name).stem.removeprefix("lib") for name in ADRENOTOOLS_HOOKS]
    run([tools.cmake, "--build", tree, "--target", *hooks, *jobs], cwd=ROOT, env=environment)
    for name in ADRENOTOOLS_HOOKS:
        found = [path for path in tree.glob(f"**/{name}") if "CMakeFiles" not in path.parts]
        if not found:
            raise AndroidError(f"{name} was not built in {tree}")
        shutil.copy2(found[0], prefix / "lib" / name)
    # The generator in the kit is an Android program; the PC uses its own
    # (host_generator), so it goes, with the exported targets' check for it.
    shutil.rmtree(prefix / "bin", ignore_errors=True)
    for targets in (prefix / "lib" / "cmake" / "rexglue").glob("rexglueTargets-*.cmake"):
        lines = targets.read_text(encoding="utf-8").splitlines(keepends=True)
        targets.write_text("".join(line for line in lines if not (
            line.startswith("list(APPEND _cmake_import_check")
            and "rex::rexglue " in line)), encoding="utf-8")
    ffx_src = sdk / "thirdparty" / "fidelityfx-vk"
    if (ffx_src / "CMakeLists.txt").is_file():
        ffx = work / "fidelityfx-vk"
        run([tools.cmake, "-S", ffx_src, "-B", ffx, "-G", "Ninja",
             f"-DCMAKE_MAKE_PROGRAM={tools.ninja}", "-DCMAKE_BUILD_TYPE=Release", *android,
             "-DANDROID_STL=c++_static"], cwd=ROOT, env=environment)
        run([tools.cmake, "--build", ffx, "--target", "amd_fidelityfx_vk", *jobs], cwd=ROOT,
            env=environment)
        upscalers = prefix / "share" / "rexglue" / "upscalers" / "fidelityfx"
        upscalers.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ffx / "ffx-api" / FIDELITYFX_LIBRARY, upscalers / FIDELITYFX_LIBRARY)
        if (ffx_src / "LICENSE.txt").is_file():
            shutil.copy2(ffx_src / "LICENSE.txt", upscalers / "LICENSE.txt")
    for folder, pattern in KIT_SOURCES:
        for path in sorted((sdk / folder).glob(pattern)):
            if path.is_file():
                target = prefix / "share" / "rexglue" / "source" / path.relative_to(sdk)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(path, target)
    # The app's code and resources for this release's version.
    staging = work / "java"
    if staging.exists():
        shutil.rmtree(staging)
    version_name, version_code = _version()
    base, dex = _java_parts(tools, staging, version_name, version_code, debuggable=False)
    (prefix / "android").mkdir()
    shutil.copy2(base, prefix / "android" / "base.apk")
    shutil.copy2(dex, prefix / "android" / "classes.dex")
    kit = {"schema_version": 1, "platform": "android-arm64", "shiftglue_revision": revision,
           "configuration": "Release", "flags": SHELL_FLAGS, "ndk": CONFIG["android_sdk"]["ndk"],
           "min_sdk": CONFIG["min_sdk"], "version": [version_name, version_code]}
    (prefix / "kit.json").write_text(json.dumps(kit, indent=2) + "\n", encoding="utf-8")
    run([tools.python, ROOT / "tools" / "repack-toolchain.py", "kit", "--kind", "apk-shell",
         "--top", "android-shell", "--source", prefix, "--output", args.output.resolve()],
        cwd=ROOT)
    return 0


def bundled_driver_files(work_dir: Path | None = None, repo_root: Path | None = None,
                         allow_download: bool = True) -> list[tuple[Path, str]]:
    """The bundled drivers (turnip-shift-v1, turnip-gen8-v37): binaries from
    .local/android/drivers/<name> (auto-downloaded if pinned in
    config/android-toolchain.json["drivers"]), paired with notices from
    android/drivers/<name>."""
    work = work_dir or WORK
    root = repo_root or ROOT
    files = []
    for name in BUNDLED_DRIVERS:
        binary = work / "drivers" / name
        found = sorted(binary.glob("*")) if binary.is_dir() else []
        entry = CONFIG.get("drivers", {}).get(name)
        if allow_download and not any(path.suffix == ".so" for path in found) and entry:
            try:
                archive = download(entry, f"the {name} driver")
                unpack(archive, binary)
                archive.unlink()
                found = sorted(binary.glob("*"))
            except AndroidError as error:
                print(f"warning: {error}")
        if not any(path.suffix == ".so" for path in found):
            print(f"warning: bundled driver {name} is missing from {binary}; not packaged")
            continue
        notice = root / "android" / "drivers" / name
        notice_files = sorted(notice.glob("*")) if notice.is_dir() else []
        seen: set[str] = set()
        for path in found + notice_files:
            if path.is_file() and path.name not in seen:
                seen.add(path.name)
                files.append((path, f"assets/drivers/{name}/{path.name}"))
    return files


def _java_parts(tools: Tools, staging: Path, version_name: str, version_code: int,
                debuggable: bool = False) -> tuple[Path, Path]:
    """The linked manifest and resources (an APK without code) and
    classes.dex, made with aapt2, javac and d8."""
    (staging / "classes").mkdir(parents=True, exist_ok=True)
    (staging / "dex").mkdir(exist_ok=True)
    manifest = (ROOT / "android" / "AndroidManifest.xml").read_text(encoding="utf-8")
    manifest = manifest.replace("<manifest ", f'<manifest package="{PACKAGE}" ', 1)
    (staging / "AndroidManifest.xml").write_text(manifest, encoding="utf-8")
    unsigned = staging / "unsigned.apk"
    resources = staging / "resources.zip"
    run([tools.aapt2, "compile", "--dir", ROOT / "android" / "res", "-o", resources])
    run([tools.aapt2, "link", "-o", unsigned, "-I", tools.android_jar,
         "--manifest", staging / "AndroidManifest.xml", resources,
         "--min-sdk-version", str(CONFIG["min_sdk"]),
         "--target-sdk-version", str(CONFIG["target_sdk"]),
         "--version-name", version_name, "--version-code", str(version_code),
         *(["--debug-mode"] if debuggable else [])])
    sdl_java = rexsdk_dir() / "thirdparty" / "sdl3" / "android-project" \
        / "app" / "src" / "main" / "java"
    sources = sorted(sdl_java.rglob("*.java")) + sorted((ROOT / "android" / "java").rglob("*.java"))
    run([tools.javac, "-source", "1.8", "-target", "1.8", "-nowarn", "-Xlint:-options",
         "-bootclasspath", tools.android_jar, "-classpath", tools.android_jar,
         "-encoding", "UTF-8", "-d", staging / "classes", *sources])
    # One jar rather than a path per class: d8 is a .bat on Windows, and
    # cmd.exe refuses a command line longer than 8191 characters.
    classes = staging / "classes.jar"
    with zipfile.ZipFile(classes, "w", zipfile.ZIP_DEFLATED) as jar:
        for path in sorted((staging / "classes").rglob("*.class")):
            jar.write(path, path.relative_to(staging / "classes").as_posix())
    run([tools.d8, "--release", "--min-api", str(CONFIG["min_sdk"]), "--lib", tools.android_jar,
         "--output", staging / "dex", classes])
    return unsigned, staging / "dex" / "classes.dex"


def package(args: argparse.Namespace, tools: Tools | None = None) -> int:
    tools = tools or Tools()
    directory = build_directory()
    debuggable = getattr(args, "debuggable", False)
    # Built against the shell (the configured kit), the runtime and hooks
    # are the shell's, never a stale copy a source build left behind.
    kit = _cached(directory, "LAVENDER_SHIFT_SHIFTGLUE_KIT") or ""
    shell = None if debuggable else (SHELL if kit and Path(kit) == SHELL and shell_ready() else None)
    libraries = []
    # The SDK's own libraries land in its output folder (out/android-arm64).
    places = [directory, rexsdk_dir() / "out" / "android-arm64"]
    for name in NATIVE_LIBRARIES + ADRENOTOOLS_HOOKS:
        prebuilt = shell and (name in SHELL_LIBRARIES or name in ADRENOTOOLS_HOOKS)
        found = [path for place in ([shell / "lib"] if prebuilt else places)
                 for path in place.glob(f"**/{name}") if "CMakeFiles" not in path.parts]
        if not found:
            raise AndroidError(f"{name} is not built in {directory}")
        libraries.append(max(found, key=lambda path: path.stat().st_mtime))
    fidelityfx = (shell / "share" / "rexglue" / "upscalers" / "fidelityfx" if shell
                  else directory / "fidelityfx-vk" / "ffx-api") / FIDELITYFX_LIBRARY
    if fidelityfx.is_file():
        libraries.append(fidelityfx)
    engine = shift_engine_dir()
    ft_places = [
        ROOT / "android" / "libs" / CONFIG["abi"],
        directory,
    ]
    if engine is not None:
        ft_places.append(engine / "out" / "android-arm64-forzatech" / "libs")
        ft_places.append(engine / "build-android-arm64" / "libs")
    for name in FORZATECH_LIBRARIES:
        for place in ft_places:
            if not place.is_dir():
                continue
            found = [path for path in place.glob(f"**/{name}") if "CMakeFiles" not in path.parts]
            if found:
                libraries.append(max(found, key=lambda path: path.stat().st_mtime))
                break
    libraries.append(tools.libcxx)

    staging = WORK / "package"
    if staging.exists():
        shutil.rmtree(staging)
    (staging / "lib").mkdir(parents=True)
    version_name, version_code = _version()
    if shell:
        unsigned = staging / "unsigned.apk"
        shutil.copy2(shell / "android" / "base.apk", unsigned)
        dex = shell / "android" / "classes.dex"
    else:
        unsigned, dex = _java_parts(tools, staging, version_name, version_code, debuggable)

    # The device gets libraries without debug sections; the PC keeps the
    # originals for symbolizing crash reports.
    stripped = []
    for library in libraries:
        target = staging / "lib" / library.name
        run([tools.strip, "--strip-debug", "-o", target, library])
        stripped.append(target)
    # Android 15 devices with 16 KiB pages refuse libraries whose load
    # segments are aligned to less.
    readelf = tools.llvm_bin / _exe("llvm-readelf")
    for library in stripped:
        segments = subprocess.run([str(readelf), "-lW", str(library)], capture_output=True,
                                  text=True).stdout.splitlines()
        aligns = {int(line.split()[-1], 16) for line in segments if line.strip().startswith("LOAD")}
        if not aligns or min(aligns) < 0x4000:
            raise AndroidError(f"{library.name} has load segments aligned below 16 KiB")

    manifest = _build_manifest(version_name, libraries)
    (staging / "lavender_shift_build.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    driver_entries = bundled_driver_files()
    with zipfile.ZipFile(unsigned, "a", compression=zipfile.ZIP_DEFLATED,
                         strict_timestamps=False) as apk:
        apk.write(dex, "classes.dex")
        apk.write(staging / "lavender_shift_build.json", "assets/lavender_shift_build.json")
        for library in stripped:
            apk.write(library, f"lib/{CONFIG['abi']}/{library.name}")
        for path, name in driver_entries:
            apk.write(path, name)

    output = WORK / "lavender-shift.apk"
    signing = WORK / "signing"
    key, certificate = apk_sign.signing_key(signing, signing / "lavender-shift-local.keystore")
    output.write_bytes(apk_sign.sign(unsigned.read_bytes(), key, certificate))
    output.with_name(output.name + ".idsig").unlink(missing_ok=True)
    size = output.stat().st_size
    packaged_drivers = sorted({name.split("/")[2] for _, name in driver_entries})
    (WORK / "lavender-shift.json").write_text(json.dumps({
        "schema_version": 1,
        "version": version_name,
        "built_utc": manifest["built_utc"],
        "bytes": size,
        "drivers": packaged_drivers,
    }, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"apk": str(output), "bytes": size, "version": version_name,
                      "libraries": [path.name for path in stripped],
                      "drivers": packaged_drivers}))
    return 0


def install(args: argparse.Namespace) -> int:
    tools = Tools()
    apk = WORK / "lavender-shift.apk"
    if not apk.is_file():
        raise AndroidError("build the package first (lavender_android.py build)")
    adb(tools, args, "install", "-r", apk)
    return 0


def push_data(args: argparse.Namespace) -> int:
    """The extracted disc and title update, pushed with --sync so an
    interrupted copy resumes and an unchanged file is not sent again, and
    the PC's ahead-of-time pipelines (tools/prepare_shaders.ps1)."""
    tools = Tools()
    game = ROOT / ".local" / "game"
    if not (game / "disc" / "default.xex").is_file():
        raise AndroidError(f"the extracted game is not at {game / 'disc'}")
    remote = device_root(tools, args)
    adb(tools, args, "shell", "mkdir", "-p", f"{remote}/game/disc", f"{remote}/game/update",
        f"{remote}/user")
    for folder in ("disc", "update"):
        # adbd may not create folders under Android/data on internal storage
        # ("remote secure_mkdirs failed: Operation not permitted") while the
        # shell may, so the shell makes the tree first and adb pushes into it.
        folders = sorted(f"{remote}/game/{folder}/{path.relative_to(game / folder).as_posix()}"
                         for path in (game / folder).rglob("*") if path.is_dir())
        for start in range(0, len(folders), 64):
            adb(tools, args, "shell", "mkdir -p " + " ".join(f"'{path}'" for path in
                                                          folders[start:start + 64]))
        for entry in sorted((game / folder).iterdir()):
            adb(tools, args, "push", "--sync", entry, f"{remote}/game/{folder}/")
    pipelines = (args.user_root or ROOT / ".local" / "user") / "cache" / "shaders" / "shareable" \
        / AOT_PIPELINES
    if pipelines.is_file():
        shareable = f"{remote}/user/cache/shaders/shareable"
        adb(tools, args, "shell", "mkdir", "-p", shareable)
        adb(tools, args, "push", pipelines, f"{shareable}/{pipelines.name}", stdout=subprocess.DEVNULL)
    share_with_app(tools, args, f"{remote}/game", f"{remote}/user")
    print(f"game files in {remote}/game")
    return 0


def push_driver(args: argparse.Namespace) -> int:
    """A custom Vulkan driver packaged for adrenotools (a .zip with meta.json
    and the .so, or a folder of them) into user/drivers/<name>; the game
    loads it with --android_gpu_driver=<name>."""
    tools = Tools()
    source = args.driver.resolve()
    name = args.name or source.stem.lower()
    staging = WORK / "driver-staging" / name
    if staging.exists():
        shutil.rmtree(staging)
    if source.is_dir():
        shutil.copytree(source, staging)
    else:
        with zipfile.ZipFile(source) as archive:
            archive.extractall(staging)
    if not any(staging.glob("*.so")):
        raise AndroidError(f"{source} holds no driver library (.so)")
    root = device_root(tools, args)
    remote = f"{root}/user/drivers/{name}"
    adb(tools, args, "shell", "rm", "-rf", remote)
    adb(tools, args, "shell", "mkdir", "-p", remote)
    adb(tools, args, "push", f"{staging}{os.sep}.", remote, stdout=subprocess.DEVNULL)
    share_with_app(tools, args, f"{root}/user/drivers")
    print(f"driver {name}: run with --android_gpu_driver={name}")
    return 0


def _pid(tools: Tools, args: argparse.Namespace) -> str:
    return adb_output(tools, args, f"pidof {PACKAGE}")


def run_game(args: argparse.Namespace) -> int:
    tools = Tools()
    extras: list[str] = []
    game_arguments = list(args.game_arguments)
    if getattr(args, "null_gpu", False):
        game_arguments.append("--gpu_backend=null")
    if game_arguments:
        extras += ["--esa", "args", ",".join(game_arguments)]
    adb(tools, args, "shell", "am", "start", "-S", "-W", "-n", f"{PACKAGE}/{ACTIVITY}", *extras,
        stdout=subprocess.DEVNULL)
    if not getattr(args, "wait", False):
        return 0
    deadline = time.monotonic() + args.timeout
    time.sleep(3)
    while _pid(tools, args):
        if time.monotonic() > deadline:
            adb(tools, args, "shell", "am", "force-stop", PACKAGE)
            raise AndroidError(f"timed out after {args.timeout} seconds")
        time.sleep(2)
    return 0


def pull_logs(args: argparse.Namespace) -> int:
    tools = Tools()
    root = device_root(tools, args)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    destination = (args.output or WORK / "device-logs" / stamp).resolve()
    destination.mkdir(parents=True, exist_ok=True)
    for folder in ("logs", "crashes", "reports", "render-test-output"):
        subprocess.run([str(tools.adb)] + (["-s", args.serial] if args.serial else [])
                       + ["pull", f"{root}/user/{folder}", str(destination)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    with (destination / "logcat.txt").open("w", encoding="utf-8", errors="replace") as stream:
        subprocess.run([str(tools.adb)] + (["-s", args.serial] if args.serial else [])
                       + ["logcat", "-d", "-b", "main,crash"], stdout=stream)
    print(destination)
    return 0


def stop(args: argparse.Namespace) -> int:
    adb(Tools(), args, "shell", "am", "force-stop", PACKAGE)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--serial", help="adb device serial")
    sub = parser.add_subparsers(dest="command", required=True)
    command = sub.add_parser("doctor")
    command.add_argument("--install", action="store_true",
                         help="download the NDK, platform-tools and SDK packages that are missing")
    command.add_argument("--accept-licenses", action="store_true",
                         help="the player accepted the Android SDK license")
    command.set_defaults(handler=doctor)
    command = sub.add_parser("bootstrap")
    command.add_argument("--install-packages", action="store_true",
                         help="also install the pinned Android SDK packages via sdkmanager")
    command.add_argument("--accept-licenses", action="store_true",
                         help="the player accepted the Android SDK license")
    command.set_defaults(handler=bootstrap)
    command = sub.add_parser("build")
    command.add_argument("--jobs", type=int)
    command.add_argument("--debuggable", action="store_true",
                         help="let adb attach (thread dumps with debuggerd, run-as)")
    command.add_argument("--skip-forzatech", action="store_true",
                         help="skip rebuilding shift-engine native ForzaTech .so libraries")
    command.set_defaults(handler=build)
    command = sub.add_parser("package")
    command.add_argument("--debuggable", action="store_true",
                         help="let adb attach (thread dumps with debuggerd, run-as)")
    command.set_defaults(handler=package)
    command = sub.add_parser("shell")
    command.add_argument("--output", type=Path, required=True)
    command.add_argument("--jobs", type=int)
    command.set_defaults(handler=build_shell)
    sub.add_parser("install").set_defaults(handler=install)
    command = sub.add_parser("push-data")
    command.add_argument("--device-root", help="the app's files folder on the device")
    command.add_argument("--user-root", type=Path, help="PC user folder with the AOT pipelines")
    command.set_defaults(handler=push_data)
    command = sub.add_parser("push-driver")
    command.add_argument("driver", type=Path)
    command.add_argument("--name")
    command.add_argument("--device-root")
    command.set_defaults(handler=push_driver)
    command = sub.add_parser("run")
    command.add_argument("--null-gpu", action="store_true", help="no renderer (gpu_backend=null)")
    command.add_argument("--wait", action="store_true", help="wait until the game exits")
    command.add_argument("--timeout", type=float, default=1800)
    command.add_argument("game_arguments", nargs="*")
    command.set_defaults(handler=run_game)
    command = sub.add_parser("pull-logs")
    command.add_argument("--output", type=Path)
    command.add_argument("--device-root")
    command.set_defaults(handler=pull_logs)
    sub.add_parser("stop").set_defaults(handler=stop)
    args = parser.parse_args()
    try:
        return args.handler(args)
    except AndroidError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
