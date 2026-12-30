#!/usr/bin/env python3
"""The launcher's mod manager: list, switch, order, install and remove the mods
in <state>/mods.

  lavender.py mods list [--state-root DIR] [--json]
  lavender.py mods enable NAME
  lavender.py mods disable NAME
  lavender.py mods move NAME up|down
  lavender.py mods option NAME KEY VALUE    (a choice of the mod's [[option]])
  lavender.py mods install PATH [--replace] (a ZIP or a folder)
  lavender.py mods remove NAME

Every command takes --state-root and --json and prints one object matching
launcher/Shared/ModCatalog.cs:
{"result": "ok", "mods": [...], "save": {...}, "missing": [...], "build": ...,
 "mods_root": ...} or {"result": "error", "error": ...}. Mods are switched by
rewriting `enabled_mods` in <state>/config/lavender_shift.toml, as the in-game
F6 > SETTINGS > MODS menu does; the game reads it at the next start.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import stat
import sys
import tempfile
import zipfile
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

try:
    import tomllib
except ModuleNotFoundError:
    tomllib = None

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lavender_common as common  # noqa: E402
import lavender_config as config  # noqa: E402

ABI = 1  # LAVENDER_MOD_ABI_VERSION, include/lavender_mod.h
# Supported FH2 TU2 build hashes (src/mod/fh2_symbols.inc + tools/lavender_setup.py).
BUILD_NAME = "title update v2"
BUILDS = {
    "A9DEA6F1D1200AF8": BUILD_NAME,
    "516B04D7C69313CC": BUILD_NAME,
    "7D7DD5DE3142CA10": BUILD_NAME,
}
ACTIVE_BUILD_PREFIX = "A9DEA6F1D1200AF8"
NAME = re.compile(r"[A-Za-z0-9_-]{1,64}")
OPTION_KEY = re.compile(r"[a-z][a-z0-9_]{0,31}")
OPTION_VALUE = re.compile(r"[A-Za-z0-9_.+-]{1,32}")
OPTION_LIMIT = 8
CHOICE_LIMIT = 16
OPTIONS_FILE = "mod_options.json"
BUILTIN_MARKER = ".lavender-builtin"
GENERATED_MODS: frozenset[str] = frozenset({"_db_patches", "_archive_patches"})
IMAGE_SUFFIXES = (".png", ".jpg", ".jpeg")
TITLE_LIMIT = 80
TEXT_LIMIT = 4000
IMAGE_LIMIT = 8
MANAGED = {"custom_radio": "Radio"}
CONTENTS = (
    ("code", "native code"),
    ("game", "game files"),
    ("members", "archive members"),
    ("add", "archive members"),
    ("merge", "merged settings"),
    ("merge-update", "merged settings"),
    ("strings", "text"),
    ("db", "database"),
    ("textures", "textures"),
    ("shaders", "shaders"),
    ("update", "title update files"),
)


# --- Mod options ([[option]] tables in mod.toml) ----------------------------------

class OptionError(ValueError):
    pass


@dataclass(frozen=True)
class Choice:
    value: str
    label: str


@dataclass(frozen=True)
class Option:
    key: str
    title: str
    description: str
    default: str
    choices: tuple[Choice, ...]


def _option_text(table: dict, key: str, limit: int) -> str:
    value = table.get(key, "")
    return " ".join(value.split())[:limit] if isinstance(value, str) else ""


def declared_options(manifest: dict) -> list[Option]:
    tables = manifest.get("option", [])
    if tables == []:
        return []
    if not isinstance(tables, list) or not all(isinstance(t, dict) for t in tables):
        raise OptionError("options must be [[option]] tables")
    if len(tables) > OPTION_LIMIT:
        raise OptionError(f"a mod has at most {OPTION_LIMIT} options")
    options: list[Option] = []
    keys: set[str] = set()
    for table in tables:
        key = table.get("key")
        if not isinstance(key, str) or not OPTION_KEY.fullmatch(key):
            raise OptionError("an option's key is lower-case letters, digits and _, starting with a letter")
        if key in keys:
            raise OptionError(f"option {key} is declared twice")
        keys.add(key)
        raw = table.get("choices")
        if not isinstance(raw, list) or not raw or len(raw) > CHOICE_LIMIT:
            raise OptionError(f"option {key} needs 1 to {CHOICE_LIMIT} choices")
        choices: list[Choice] = []
        for entry in raw:
            value, label = (entry, entry) if isinstance(entry, str) else (
                (entry.get("value"), entry.get("label", entry.get("value")))
                if isinstance(entry, dict) else (None, None))
            if not isinstance(value, str) or not OPTION_VALUE.fullmatch(value):
                raise OptionError(f"option {key} has a choice that is not a plain value "
                                  "(letters, digits, . _ + -)")
            if not isinstance(label, str) or not label.strip():
                label = value
            if any(c.value == value for c in choices):
                raise OptionError(f"option {key} lists {value} twice")
            choices.append(Choice(value, " ".join(label.split())[:60]))
        default = table.get("default", choices[0].value)
        if not any(c.value == default for c in choices):
            raise OptionError(f"option {key}'s default is not one of its choices")
        options.append(Option(key, _option_text(table, "title", 80) or key,
                              _option_text(table, "description", 400), default, tuple(choices)))
    return options


def _stored_options(state: Path) -> dict:
    path = state / "config" / OPTIONS_FILE
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def chosen_options(state: Path, mod: str, options: list[Option]) -> dict[str, str]:
    picked = _stored_options(state).get(mod, {})
    picked = picked if isinstance(picked, dict) else {}
    values = {}
    for option in options:
        value = picked.get(option.key)
        values[option.key] = value if any(c.value == value for c in option.choices) else option.default
    return values


def choose_option(state: Path, mod: str, options: list[Option], key: str, value: str) -> None:
    option = next((o for o in options if o.key == key), None)
    if option is None:
        raise OptionError(f"{mod} has no option {key}")
    if not any(c.value == value for c in option.choices):
        raise OptionError(f"{value} is not a choice of {mod}'s {option.title}")
    data = _stored_options(state)
    entry = data.get(mod) if isinstance(data.get(mod), dict) else {}
    entry[key] = value
    data[mod] = entry
    path = state / "config" / OPTIONS_FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n",
                    encoding="utf-8", newline="\n")


# --- Config & filesystem helpers --------------------------------------------------

def config_path(state: Path) -> Path:
    return state / "config" / config.CONFIG_NAME


def enabled_mods(path: Path) -> list[str]:
    """Reads `enabled_mods` from lavender_shift.toml, matching src/mods/mods.cpp SplitList."""
    raw = config.get_value(config.read_config(path), "enabled_mods", "") or ""
    raw = raw.strip()
    if raw.startswith("[") and raw.endswith("]"):
        raw = raw[1:-1]
    seen: list[str] = []
    for part in raw.split(","):
        item = part.strip().strip('"').strip("'").strip()
        if item and item not in seen:
            seen.append(item)
    return seen


def set_enabled_mods(path: Path, mods: list[str]) -> None:
    text = config.read_config(path)
    value = config.quote_string(", ".join(mods))
    config.write_config(path, config.set_value(text, "enabled_mods", value))


def remove_written_directory(directory: Path) -> None:
    def _clear_readonly(func, path, _exc_info):
        try:
            os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
        except OSError:
            pass
        func(path)

    shutil.rmtree(directory, onerror=_clear_readonly)


def read_manifest(directory: Path) -> tuple[dict, str | None]:
    try:
        text = (directory / "mod.toml").read_text(encoding="utf-8")
    except OSError:
        return {}, "mod.toml cannot be read"
    if tomllib is None:
        return {}, "mod.toml needs Python 3.11 or newer"
    try:
        return tomllib.loads(text), None
    except tomllib.TOMLDecodeError as error:
        return {}, f"mod.toml cannot be read: {error}"


def _text(manifest: dict, key: str, limit: int) -> str:
    value = manifest.get(key)
    return " ".join(value.split())[:limit] if isinstance(value, str) else ""


def _description(manifest: dict) -> str:
    value = manifest.get("description")
    if not isinstance(value, str):
        return ""
    paragraphs = [" ".join(part.split()) for part in re.split(r"\n[ \t]*\n", value.strip())]
    return "\n\n".join(p for p in paragraphs if p)[:TEXT_LIMIT]


def _strings(manifest: dict, key: str) -> list[str]:
    value = manifest.get(key, [])
    if isinstance(value, str):
        return [item.strip() for item in value.split(",") if item.strip()]
    return [v for v in value if isinstance(v, str)] if isinstance(value, list) else []


def _images(directory: Path, manifest: dict) -> list[str]:
    found = []
    root = directory.resolve()
    for entry in _strings(manifest, "images")[:IMAGE_LIMIT]:
        path = (directory / entry).resolve()
        if path.suffix.lower() in IMAGE_SUFFIXES and path.is_relative_to(root) and path.is_file():
            found.append(str(path))
    return found


def _url(manifest: dict) -> str:
    url = _text(manifest, "url", 500)
    return url if re.match(r"https?://[^\s\"<>]+$", url) else ""


def _game_versions(manifest: dict) -> list[str]:
    value = manifest.get("game_version", "")
    values = value if isinstance(value, list) else [value]
    return [v for v in values if isinstance(v, str) and v]


def _matches(game: str, executable: str) -> bool:
    g, e = game.upper(), executable.upper()
    return e.startswith(g) or g.startswith(e)


def describe(state: Path, name: str, enabled: list[str], installed: set[str],
             executable: str = ACTIVE_BUILD_PREFIX) -> dict:
    directory = state / "mods" / name
    manifest, problem = read_manifest(directory)
    problems = [problem] if problem else []
    if not problem:
        if manifest.get("name") != name:
            problems.append("mod.toml names another mod")
        if "abi" in manifest and manifest.get("abi") != ABI:
            problems.append("made for another version of the mod system")
        versions = _game_versions(manifest)
        if versions and not any(_matches(v, sha) for v in versions for sha in BUILDS):
            problems.append("made for another game executable")
    for requirement in _strings(manifest, "requires"):
        if requirement not in installed:
            problems.append(f"needs {requirement}, which is not installed")
        elif requirement not in enabled:
            problems.append(f"needs {requirement} switched on")
    for other in _strings(manifest, "conflicts"):
        if other in enabled and other != name:
            problems.append(f"cannot run with {other}")
    options = []
    tables = manifest.get("option")
    if isinstance(tables, list) and tables and all(isinstance(t, dict) for t in tables):
        try:
            declared = declared_options(manifest)
            values = chosen_options(state, name, declared)
            options = [{"key": o.key, "title": o.title, "description": o.description,
                        "choices": [{"value": c.value, "label": c.label} for c in o.choices],
                        "value": values[o.key]} for o in declared]
        except OptionError as error:
            problems.append(f"its options cannot be read: {error}")
    builtin = (directory / BUILTIN_MARKER).is_file()
    versions = _game_versions(manifest)
    contents = list(dict.fromkeys(label for folder, label in CONTENTS
                                  if (directory / folder).is_dir()))
    if (directory / "patches.toml").is_file() and "data patches" not in contents:
        contents.append("data patches")
    if isinstance(manifest.get("library"), str) and "native code" not in contents:
        contents.insert(0, "native code")
    profile = manifest.get("profile") if isinstance(manifest.get("profile"), str) else ""
    builds = sorted({BUILDS[sha] for v in versions for sha in BUILDS if _matches(v, sha)})
    return {
        "name": name,
        "title": _text(manifest, "title", TITLE_LIMIT) or name,
        "version": _text(manifest, "version", 40),
        "author": _text(manifest, "author", TITLE_LIMIT),
        "description": _description(manifest),
        "url": _url(manifest),
        "images": _images(directory, manifest),
        "enabled": name in enabled,
        "builtin": builtin,
        "managed_by": MANAGED.get(name),
        "shares_save": manifest.get("shares_save") is True,
        "profile": profile if profile and NAME.fullmatch(profile) else "",
        "contents": contents,
        "builds": builds,
        "requires": _strings(manifest, "requires"),
        "conflicts": _strings(manifest, "conflicts"),
        "options": options,
        "problems": problems,
    }


def hidden(state: Path, name: str) -> bool:
    if name in GENERATED_MODS:
        return True
    directory = state / "mods" / name
    if not (directory / BUILTIN_MARKER).is_file():
        return False
    manifest, _ = read_manifest(directory)
    return manifest.get("always_enabled") is True


def installed_mods(state: Path) -> list[str]:
    root = state / "mods"
    if not root.is_dir():
        return []
    return sorted((p.name for p in root.iterdir()
                   if p.is_dir() and NAME.fullmatch(p.name) and (p / "mod.toml").is_file()),
                  key=str.lower)


def save_choice(state: Path, mods: list[dict]) -> dict:
    """The profile the switched-on mods play: none, or all sharing the save,
    keep the player's own; the first with `profile` plays its own new save;
    otherwise the shared modded copy. A database patch never shares the save."""
    on = [m for m in mods if m["enabled"] and not m["problems"]
          and m["name"] not in GENERATED_MODS]
    profile = next((m["profile"] for m in on if m["profile"]), "")
    if profile:
        return {"profile": f"user-{profile}", "kind": "own-mod-save",
                "mod": next(m["name"] for m in on if m["profile"] == profile)}
    if all(m["shares_save"] and "database" not in m["contents"] for m in on):
        return {"profile": "user", "kind": "own"}
    return {"profile": "user-modded", "kind": "modded"}


def listing(state: Path) -> dict:
    enabled = enabled_mods(config_path(state))
    names = installed_mods(state)
    installed = set(names)
    every = [describe(state, name, enabled, installed) for name in names]
    order = {name: index for index, name in enumerate(enabled)}
    every.sort(key=lambda m: (not m["enabled"], order.get(m["name"], 0), m["title"].lower()))
    shown = [m for m in every if not hidden(state, m["name"])]
    missing = [name for name in enabled
               if name not in installed and name not in GENERATED_MODS]
    save = save_choice(state, every)
    save["modded_copy"] = ((state / "user-modded").is_dir()
                           or (state.parent / f"{state.name}-modded").is_dir())
    return {"mods": shown, "save": save, "missing": missing,
            "build": BUILD_NAME, "mods_root": str(state / "mods")}


def require_installed(state: Path, name: str) -> None:
    if not NAME.fullmatch(name) or not (state / "mods" / name / "mod.toml").is_file():
        raise common.CommandError(f"{name} is not installed")
    if hidden(state, name):
        raise common.CommandError(f"{name} is managed by Lavender Shift itself")


def set_enabled(state: Path, name: str, on: bool) -> list[str]:
    """Switches a mod and returns the other mods switched on with it."""
    cfg = config_path(state)
    mods = enabled_mods(cfg)
    if not on:
        set_enabled_mods(cfg, [m for m in mods if m != name])
        return []
    if name in mods:
        return []
    manifest, _ = read_manifest(state / "mods" / name)
    clashes = [m for m in mods if m in _strings(manifest, "conflicts")]
    clashes += [m for m in mods if name in _strings(read_manifest(state / "mods" / m)[0],
                                                    "conflicts")]
    if clashes:
        raise common.CommandError(f"{name} cannot run with {clashes[0]}; switch that off first")
    added = [r for r in _strings(manifest, "requires")
             if r not in mods and (state / "mods" / r / "mod.toml").is_file()]
    set_enabled_mods(cfg, mods + added + [name])
    return added


def move(state: Path, name: str, direction: str) -> None:
    """Swaps a switched-on mod with its neighbour among the listed ones."""
    cfg = config_path(state)
    mods = enabled_mods(cfg)
    if name not in mods:
        raise common.CommandError(f"{name} is not switched on")
    visible = [i for i, m in enumerate(mods) if not hidden(state, m)]
    position = visible.index(mods.index(name))
    other = position + (-1 if direction == "up" else 1)
    if 0 <= other < len(visible):
        a, b = visible[position], visible[other]
        mods[a], mods[b] = mods[b], mods[a]
        set_enabled_mods(cfg, mods)


ARCHIVE_KINDS = {".7z": "7-Zip", ".rar": "RAR", ".tar": "TAR", ".gz": "gzip", ".xz": "xz",
                 ".bz2": "bzip2", ".zst": "Zstandard"}


def _not_a_zip(path: Path) -> str:
    kind = ARCHIVE_KINDS.get(path.suffix.lower())
    if kind:
        return (f"{path.name} is a {kind} archive, and mods install from a ZIP or a folder; "
                "extract it, then use Install folder on the folder with mod.toml")
    return f"{path.name} is not a ZIP; choose a mod's ZIP or its folder"


def _safe_members(archive: zipfile.ZipFile) -> None:
    for member in archive.infolist():
        name = member.filename.replace("\\", "/")
        path = PurePosixPath(name)
        if path.is_absolute() or ".." in path.parts or ":" in name or "\0" in name:
            raise common.CommandError("the ZIP holds an unsafe member path")


def _sources(root: Path) -> list[Path]:
    if (root / "mod.toml").is_file():
        return [root]
    children = sorted(p for p in root.iterdir() if p.is_dir())
    found = [p for p in children if (p / "mod.toml").is_file()]
    if not found and len(children) == 1:
        return _sources(children[0])
    return found


def install(state: Path, source: Path, replace: bool) -> list[str]:
    source = source.expanduser()
    if not source.exists():
        raise common.CommandError(f"{source} does not exist")
    mods_root = state / "mods"
    mods_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".installing-", dir=mods_root) as temporary:
        root = source.resolve()
        if root.is_file():
            try:
                with zipfile.ZipFile(root) as archive:
                    _safe_members(archive)
                    archive.extractall(temporary)
            except zipfile.BadZipFile:
                raise common.CommandError(_not_a_zip(root)) from None
            root = Path(temporary)
        folders = _sources(root)
        if not folders:
            raise common.CommandError("no mod.toml found; a mod's folder holds one")
        plan = []
        for folder in folders:
            manifest, problem = read_manifest(folder)
            if problem:
                raise common.CommandError(problem)
            name = manifest.get("name")
            if not isinstance(name, str) or not NAME.fullmatch(name):
                raise common.CommandError("mod.toml needs a name of letters, digits, _ and -")
            target = mods_root / name
            if name in GENERATED_MODS or name in MANAGED:
                raise common.CommandError(f"{name} is made by Lavender Shift itself")
            if (target / BUILTIN_MARKER).is_file():
                raise common.CommandError(f"{name} is a built-in mod and cannot be replaced")
            if target.exists() and not replace:
                raise common.CommandError(f"{name} is already installed")
            plan.append((folder, name, target))
        for folder, name, target in plan:
            staging = Path(temporary) / f".{name}.staging"
            shutil.copytree(folder, staging)
            if target.exists():
                remove_written_directory(target)
            common.rename(staging, target)
    return [name for _, name, _ in plan]


def remove(state: Path, name: str) -> None:
    require_installed(state, name)
    directory = state / "mods" / name
    if (directory / BUILTIN_MARKER).is_file():
        raise common.CommandError(f"{name} is built in; switch it off instead")
    if name in MANAGED:
        raise common.CommandError(f"{name} is removed on the {MANAGED[name]} screen")
    set_enabled(state, name, False)
    remove_written_directory(directory)


def run(args: argparse.Namespace) -> dict:
    state = common.state_root(args.state_root)
    command = args.mods_command
    notes: dict = {}
    if command != "list":
        common.require_game_closed("changing mods")
        config_path(state).parent.mkdir(parents=True, exist_ok=True)
    if command in ("enable", "disable", "move", "option"):
        require_installed(state, args.name)
    if command == "option":
        manifest, problem = read_manifest(state / "mods" / args.name)
        if problem:
            raise common.CommandError(problem)
        try:
            declared = declared_options(manifest)
            choose_option(state, args.name, declared, args.key, args.value)
        except OptionError as error:
            raise common.CommandError(str(error)) from None
    if command == "enable":
        notes["also_enabled"] = set_enabled(state, args.name, True)
    elif command == "disable":
        set_enabled(state, args.name, False)
    elif command == "move":
        move(state, args.name, args.direction)
    elif command == "install":
        notes["installed"] = install(state, args.path, args.replace)
    elif command == "remove":
        remove(state, args.name)
    return {"result": "ok", **listing(state), **notes}


def add_parser(commands) -> None:
    parser = commands.add_parser("mods", help="list, switch, order, install and remove mods")
    sub = parser.add_subparsers(dest="mods_command", required=True)
    sub.add_parser("list", help="the installed mods, switched-on ones first in load order")
    for action, text in (("enable", "switch a mod on (and the mods it requires)"),
                         ("disable", "switch a mod off"),
                         ("remove", "switch a mod off and delete its folder")):
        sub.add_parser(action, help=text).add_argument("name")
    moving = sub.add_parser("move", help="load a switched-on mod earlier (up) or later (down)")
    moving.add_argument("name")
    moving.add_argument("direction", choices=("up", "down"))
    choosing = sub.add_parser("option",
                              help="choose a value of a mod's option (applies at the next start)")
    choosing.add_argument("name")
    choosing.add_argument("key")
    choosing.add_argument("value")
    installing = sub.add_parser("install", help="install mods from a ZIP or a folder")
    installing.add_argument("path", type=Path)
    installing.add_argument("--replace", action="store_true",
                            help="replace an installed mod of the same name")
    for action in sub.choices.values():
        action.add_argument("--state-root", type=Path)
        action.add_argument("--json", action="store_true")


def main(args: argparse.Namespace) -> int:
    return common.run_command(run, args)
