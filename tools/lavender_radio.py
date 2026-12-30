#!/usr/bin/env python3
"""Custom radio stations and host music for `lavender.py radio`.

Forza Horizon 2 (Xbox 360) has three music stations (verified from
media/audio/radio/RadioSystem.xml):

  Radio1  HORIZON PULSE
  Radio2  HORIZON BASS ARENA
  Radio3  HORIZON XS

A station has a name, the folders and files its music comes from, an optional
PNG logo, and whether its tracks replace the slot's playlist or are added to
it. The stations live in <state>/config/radio-stations.json; `build` stages
the custom_radio mod (and syncs host-music tracks for MP3/WAV playback via
lavender_music* cvars when built).

  lavender.py radio list
  lavender.py radio create NAME [--slot Radio1] [--add]
  lavender.py radio rename SLOT NAME
  lavender.py radio delete SLOT
  lavender.py radio add SLOT PATH...       (folders or audio files)
  lavender.py radio remove SLOT PATH...
  lavender.py radio logo SLOT PNG | --clear
  lavender.py radio mode SLOT replace|add
  lavender.py radio ffmpeg PATH | --clear
  lavender.py radio host-music [--enable | --disable] [--folder PATH]
                               [--shuffle true|false] [--volume 0-100]
  lavender.py radio build

Every command takes --state-root and --json. Encoding non-MP3/WAV audio needs
FFmpeg: the path set with `radio ffmpeg`, LAVENDER_SHIFT_FFMPEG, or ffmpeg on
the PATH.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lavender_common as common  # noqa: E402
import lavender_config as config  # noqa: E402
import lavender_mods as mods  # noqa: E402

STORE = Path("config") / "radio-stations.json"
SCHEMA = "lavender-shift.radio-stations.v1"
MOD = "custom_radio"
MARKER = ".lavender-radio"
NAME_LIMIT = 40
AUDIO_SUFFIXES = frozenset({".mp3", ".wav", ".flac", ".ogg", ".m4a", ".aac", ".opus", ".wma"})
HOST_MUSIC_SUFFIXES = frozenset({".mp3", ".wav"})

# Verified from FH2 Xbox 360 retail media/audio/radio/RadioSystem.xml.
SLOTS = {
    "Radio1": {"stock": "HORIZON PULSE"},
    "Radio2": {"stock": "HORIZON BASS ARENA"},
    "Radio3": {"stock": "HORIZON XS"},
}


class RadioError(common.CommandError):
    """A station change that cannot be made, with the reason for the player."""


# ---- the store ---------------------------------------------------------------

def load(state: Path) -> dict:
    path = state / STORE
    if not path.is_file():
        return {"schema": SCHEMA, "stations": []}
    data = json.loads(path.read_text(encoding="utf-8"))
    if data.get("schema") != SCHEMA:
        raise RadioError(f"{path} is not a station list this version reads")
    return data


def save(state: Path, data: dict) -> None:
    path = state / STORE
    path.parent.mkdir(parents=True, exist_ok=True)
    data["stations"].sort(key=lambda s: s["slot"])
    temporary = path.with_suffix(".tmp")
    temporary.write_bytes((json.dumps(data, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))
    temporary.replace(path)


def slot_of(value: str) -> str:
    slot = f"Radio{value}" if value in ("1", "2", "3") else value[:1].upper() + value[1:].lower()
    if slot not in SLOTS:
        raise RadioError(f"{value} is not a station slot; use Radio1, Radio2 or Radio3")
    return slot


def find(data: dict, slot: str) -> dict:
    for station in data["stations"]:
        if station["slot"] == slot:
            return station
    raise RadioError(f"no custom station on {slot}")


def clean_name(name: str) -> str:
    name = " ".join(name.split())
    if not name:
        raise RadioError("a station needs a name")
    if len(name) > NAME_LIMIT:
        raise RadioError(f"station names are at most {NAME_LIMIT} characters")
    return name


def find_music(folder: Path) -> list[Path]:
    found: list[Path] = []
    for path in sorted(folder.rglob("*"), key=lambda p: str(p).lower()):
        if path.is_file() and path.suffix.lower() in AUDIO_SUFFIXES:
            found.append(path)
    return found


def tracks(station: dict) -> tuple[list[Path], list[str]]:
    """The station's audio files in play order, and the sources now missing."""
    files: list[Path] = []
    missing: list[str] = []
    for source in station["sources"]:
        path = Path(source)
        if path.is_dir():
            files += find_music(path)
        elif path.is_file() and path.suffix.lower() in AUDIO_SUFFIXES:
            files.append(path)
        else:
            missing.append(source)
    return list(dict.fromkeys(files)), missing


def find_ffmpeg(data: dict) -> str | None:
    for candidate in (data.get("ffmpeg"), os.environ.get("LAVENDER_SHIFT_FFMPEG")):
        if candidate and Path(candidate).is_file():
            return str(Path(candidate))
    return shutil.which("ffmpeg")


def host_music_state(state: Path) -> dict:
    text = config.read_config(mods.config_path(state))
    return {
        "enabled": (config.get_value(text, "lavender_music", "false") or "false").lower() == "true",
        "folder": config.get_value(text, "lavender_music_folder", "") or "",
        "shuffle": (config.get_value(text, "lavender_music_shuffle", "false") or "false").lower() == "true",
        "volume": config.to_int(config.get_value(text, "lavender_music_volume", "80")),
    }


def describe(state: Path, data: dict) -> dict:
    stations = []
    for station in data["stations"]:
        files, missing = tracks(station)
        stations.append(dict(station, tracks=len(files), missing=missing,
                             replaces=SLOTS[station["slot"]]["stock"]))
    mod = state / "mods" / MOD
    built = mod / MARKER
    cfg = mods.config_path(state)
    return {
        "stations": stations,
        "free_slots": [s for s in SLOTS if s not in {x["slot"] for x in data["stations"]}],
        "ffmpeg": find_ffmpeg(data),
        "built": built.is_file(),
        "enabled": MOD in mods.enabled_mods(cfg),
        "out_of_date": bool(data.get("changed")) or (bool(data["stations"]) and not built.is_file()),
        "host_music": host_music_state(state),
    }


# ---- PNG validation ----------------------------------------------------------

def read_png(data: bytes) -> tuple[int, int, bytes]:
    """Decode an 8-bit, non-interlaced PNG of any color type to RGBA."""
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise RadioError("the logo is not a PNG file")
    at, header, compressed, palette, transparency = 8, None, b"", b"", b""
    while at + 8 <= len(data):
        size, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + size]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = body
        elif kind == b"tRNS":
            transparency = body
        elif kind == b"IDAT":
            compressed += body
        at += 12 + size
    if header is None:
        raise RadioError("the logo PNG has no header")
    width, height, depth, color, _, _, interlace = header
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color)
    if depth != 8 or interlace or channels is None:
        raise RadioError("logos must be 8-bit, non-interlaced PNG files")
    raw, stride = zlib.decompress(compressed), channels * width
    rows, previous = [], bytearray(stride)
    for row in range(height):
        line = raw[row * (stride + 1):(row + 1) * (stride + 1)]
        kind, current = line[0], bytearray(line[1:])
        for i in range(stride):
            left = current[i - channels] if i >= channels else 0
            up, corner = previous[i], previous[i - channels] if i >= channels else 0
            if kind == 1:
                current[i] = (current[i] + left) & 0xFF
            elif kind == 2:
                current[i] = (current[i] + up) & 0xFF
            elif kind == 3:
                current[i] = (current[i] + (left + up) // 2) & 0xFF
            elif kind == 4:
                estimate = left + up - corner
                distances = (abs(estimate - left), abs(estimate - up), abs(estimate - corner))
                current[i] = (current[i] + (left, up, corner)[distances.index(min(distances))]) & 0xFF
        rows.append(current)
        previous = current
    rgba = bytearray(4 * width * height)
    for y, row in enumerate(rows):
        for x in range(width):
            at = 4 * (y * width + x)
            if color == 6:
                rgba[at:at + 4] = row[4 * x:4 * x + 4]
            elif color == 2:
                rgba[at:at + 4] = bytes(row[3 * x:3 * x + 3]) + b"\xff"
            elif color == 4:
                rgba[at:at + 4] = bytes((row[2 * x],) * 3 + (row[2 * x + 1],))
            elif color == 0:
                rgba[at:at + 4] = bytes((row[x],) * 3) + b"\xff"
            else:
                index = row[x]
                alpha = transparency[index] if index < len(transparency) else 255
                rgba[at:at + 4] = palette[3 * index:3 * index + 3] + bytes((alpha,))
    return width, height, bytes(rgba)


# ---- build -------------------------------------------------------------------

def build(state: Path, data: dict) -> dict:
    cfg = mods.config_path(state)
    mod = state / "mods" / MOD
    if not data["stations"]:
        if mod.exists():
            if not (mod / MARKER).exists():
                raise RadioError(f"{mod} was not made by Lavender Shift; leaving it alone")
            mods.remove_written_directory(mod)
        mods.set_enabled_mods(cfg, [m for m in mods.enabled_mods(cfg) if m != MOD])
        data.pop("changed", None)
        save(state, data)
        return {"result": "removed", "mod": str(mod)}

    resolved: list[tuple[dict, list[Path]]] = []
    needs_ffmpeg = False
    for station in data["stations"]:
        files, missing = tracks(station)
        if missing:
            raise RadioError(f"{station['name']}: {', '.join(missing)} cannot be found")
        if not files:
            raise RadioError(f"{station['name']} has no music yet; add a folder or files")
        if station.get("logo") and not Path(station["logo"]).is_file():
            raise RadioError(f"{station['name']}: the logo {station['logo']} cannot be found")
        if any(f.suffix.lower() not in HOST_MUSIC_SUFFIXES for f in files):
            needs_ffmpeg = True
        resolved.append((station, files))

    ffmpeg = find_ffmpeg(data)
    if needs_ffmpeg and not ffmpeg:
        raise RadioError("FFmpeg is needed to encode non-MP3/WAV music; set its path with "
                         "`radio ffmpeg` or put ffmpeg on the PATH")

    staging = mod.with_name(f".{MOD}.staging")
    if staging.exists():
        mods.remove_written_directory(staging)
    (staging / "music").mkdir(parents=True, exist_ok=True)
    playlists = []
    members: list[str] = []
    total_tracks = 0
    try:
        for station, files in resolved:
            slot = station["slot"]
            slot_dir = staging / "music" / slot
            slot_dir.mkdir(parents=True, exist_ok=True)
            staged_files = []
            for index, src in enumerate(files, start=1):
                if src.suffix.lower() in HOST_MUSIC_SUFFIXES:
                    dst = slot_dir / f"{index:03d}_{src.name}"
                    shutil.copy2(src, dst)
                else:
                    dst = slot_dir / f"{index:03d}_{src.stem}.wav"
                    completed = subprocess.run(
                        [ffmpeg, "-y", "-i", str(src), "-ar", "44100", "-ac", "2", str(dst)],
                        capture_output=True, text=True, errors="replace")
                    if completed.returncode:
                        raise RadioError(f"FFmpeg failed encoding {src.name}: "
                                         f"{completed.stderr.strip()[-200:]}")
                staged_files.append(dst.relative_to(staging).as_posix())
                members.append(dst.relative_to(staging).as_posix())
                total_tracks += 1
            if station.get("logo"):
                logo_dst = staging / "music" / f"{slot}.png"
                shutil.copy2(station["logo"], logo_dst)
                members.append(logo_dst.relative_to(staging).as_posix())
            playlists.append({
                "slot": slot,
                "name": station["name"],
                "replaces": SLOTS[slot]["stock"],
                "mode": station["mode"],
                "tracks": staged_files,
            })

        (staging / "mod.toml").write_text(
            f'name = "{MOD}"\n'
            'title = "Custom Radio"\n'
            'version = "1.0"\n'
            'author = "Lavender Shift"\n'
            'description = "Custom radio playlists built from your own music."\n'
            'shares_save = true\n',
            encoding="utf-8",
        )
        (staging / "stations.json").write_text(
            json.dumps({"schema": SCHEMA, "playlists": playlists}, indent=2,
                       ensure_ascii=False) + "\n",
            encoding="utf-8",
        )
        (staging / MARKER).write_text("1\n", encoding="utf-8")
        if mod.exists():
            if not (mod / MARKER).exists():
                raise RadioError(f"{mod} was not made by Lavender Shift; leaving it alone")
            mods.remove_written_directory(mod)
        mod.parent.mkdir(parents=True, exist_ok=True)
        common.rename(staging, mod)
    finally:
        if staging.exists():
            mods.remove_written_directory(staging)

    current = mods.enabled_mods(cfg)
    if MOD not in current:
        mods.set_enabled_mods(cfg, current + [MOD])
    data.pop("changed", None)
    save(state, data)
    return {"result": "built", "mod": str(mod), "tracks": total_tracks,
            "playlists": playlists, "members": sorted(members)}


# ---- commands ----------------------------------------------------------------

def run_host_music(state: Path, args: argparse.Namespace) -> dict:
    cfg = mods.config_path(state)
    text = config.read_config(cfg) if cfg.is_file() else config.default_config()
    if args.enable:
        text = config.set_value(text, "lavender_music", "true")
    elif args.disable:
        text = config.set_value(text, "lavender_music", "false")
    if args.folder is not None:
        text = config.set_value(text, "lavender_music_folder", config.quote_string(args.folder))
    if args.shuffle is not None:
        text = config.set_value(text, "lavender_music_shuffle", args.shuffle)
    if args.volume is not None:
        text = config.set_value(text, "lavender_music_volume", str(args.volume))
    config.write_config(cfg, text)
    return {"result": "ok", "host_music": host_music_state(state)}


def run(args: argparse.Namespace) -> dict:
    state = common.state_root(args.state_root)
    command = args.radio_command
    if command == "host-music":
        return run_host_music(state, args)
    data = load(state)
    if command == "list":
        return describe(state, data)
    if command == "build":
        return build(state, data)
    if command == "ffmpeg":
        if args.clear:
            data.pop("ffmpeg", None)
        else:
            if not args.path or not Path(args.path).is_file():
                raise RadioError("give the path of ffmpeg itself, or --clear")
            data["ffmpeg"] = str(Path(args.path).resolve())
        save(state, data)
        return describe(state, data)
    if command == "create":
        taken = {s["slot"] for s in data["stations"]}
        slot = slot_of(args.slot) if args.slot else next((s for s in SLOTS if s not in taken), None)
        if slot is None:
            raise RadioError("all three station slots have a custom station; delete one first")
        if slot in taken:
            raise RadioError(f"{slot} already has a custom station")
        data["stations"].append({"slot": slot, "name": clean_name(args.name),
                                 "mode": "add" if args.add else "replace", "sources": [],
                                 "logo": None})
    else:
        station = find(data, slot_of(args.slot))
        if command == "rename":
            station["name"] = clean_name(args.name)
        elif command == "delete":
            data["stations"].remove(station)
        elif command == "mode":
            station["mode"] = args.mode
        elif command == "add":
            for path in args.paths:
                resolved = Path(path).resolve()
                if not resolved.exists():
                    raise RadioError(f"{path} does not exist")
                if str(resolved) not in station["sources"]:
                    station["sources"].append(str(resolved))
        elif command == "remove":
            wanted = {str(Path(path).resolve()).lower() for path in args.paths}
            station["sources"] = [s for s in station["sources"] if s.lower() not in wanted]
        elif command == "logo":
            if args.clear:
                station["logo"] = None
            else:
                if not args.png:
                    raise RadioError("give a PNG file, or --clear")
                read_png(Path(args.png).read_bytes())
                station["logo"] = str(Path(args.png).resolve())
    data["changed"] = True
    save(state, data)
    return describe(state, data)


def add_parser(commands) -> None:
    parser = commands.add_parser("radio", help="custom radio stations and host music")
    sub = parser.add_subparsers(dest="radio_command", required=True)

    def command(name: str, help_text: str):
        child = sub.add_parser(name, help=help_text)
        child.add_argument("--state-root", type=Path)
        child.add_argument("--game-root", type=Path)
        child.add_argument("--json", action="store_true")
        return child

    command("list", "show the custom stations")
    create = command("create", "make a station on a free slot")
    create.add_argument("name")
    create.add_argument("--slot", help="Radio1, Radio2 or Radio3 (default: the first free)")
    create.add_argument("--add", action="store_true",
                        help="add the music to the stock playlist instead of replacing it")
    rename = command("rename", "rename a station")
    rename.add_argument("slot")
    rename.add_argument("name")
    command("delete", "delete a station; its slot plays the stock station again").add_argument("slot")
    for name, help_text in (("add", "add folders or audio files"),
                            ("remove", "remove folders or files")):
        child = command(name, help_text)
        child.add_argument("slot")
        child.add_argument("paths", nargs="+")
    logo = command("logo", "set the station's logo from a PNG")
    logo.add_argument("slot")
    logo.add_argument("png", nargs="?")
    logo.add_argument("--clear", action="store_true")
    mode = command("mode", "replace the stock playlist, or add to it")
    mode.add_argument("slot")
    mode.add_argument("mode", choices=("replace", "add"))
    ffmpeg = command("ffmpeg", "set the FFmpeg used to encode non-MP3/WAV music")
    ffmpeg.add_argument("path", nargs="?")
    ffmpeg.add_argument("--clear", action="store_true")
    host = command("host-music", "configure Lavender Shift's Your Music player (lavender_music*)")
    toggle = host.add_mutually_exclusive_group()
    toggle.add_argument("--enable", action="store_true")
    toggle.add_argument("--disable", action="store_true")
    host.add_argument("--folder", help="music folder path (empty uses <state>/music)")
    host.add_argument("--shuffle", choices=("true", "false"))
    host.add_argument("--volume", type=int, choices=range(0, 101), metavar="0-100")
    command("build", "build and enable the custom_radio mod").add_argument("--build-directory")


def main(args: argparse.Namespace) -> int:
    try:
        result = run(args)
    except (RadioError, OSError, json.JSONDecodeError) as error:
        if args.json:
            print(json.dumps({"result": "error", "error": str(error)}, ensure_ascii=False))
        else:
            print(f"error: {error}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps(result, ensure_ascii=False))
    else:
        for station in result.get("stations", []):
            print(f"{station['slot']}: {station['name']} ({station['mode']}, "
                  f"{station['tracks']} tracks, instead of {station['replaces']})")
        for key, value in result.items():
            if key != "stations":
                print(f"{key}: {value}")
    return 0
