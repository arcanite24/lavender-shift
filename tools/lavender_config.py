#!/usr/bin/env python3
"""The launcher's runtime settings (<state>/config/lavender_shift.toml).

  lavender.py config get                  the settings the panel shows
  lavender.py config apply [--resolution-scale N] [--output-scaling M]
                           [--treasure-map true|false] [--game-preset P] ...
  lavender.py config reset                back up the file, write the defaults
  lavender.py config restore              back up the file, restore the newest backup
  lavender.py config treasure-map on|off  the Treasure Map DLC switch

Every command takes --state-root (default .local/user) and --json, and prints
one lavender-shift.graphics-settings.v2 object. `apply` writes only the
settings passed: the in-game settings screen (F6) edits the same file.

The file is edited by the rules of src/config/host_config.cpp:

- A setting is the first line whose name, after leading spaces or tabs, is
  followed by optional spaces or tabs and '='.
- Its value runs to a '#' or the end of the line, trimmed, with the
  surrounding quotes of a string removed; an empty value counts as absent.
- Setting a value replaces that line (not its line ending) with
  `name = value`, or appends the line using the file's line ending.
- Files are written through a temporary file and end with one line ending.
- A backup is a copy in config/backups/lavender_shift-<UTC time>.toml.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import sys
import uuid
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lavender_common as common  # noqa: E402

SCHEMA = 31
CONFIG_NAME = "lavender_shift.toml"


# --- host_config.cpp rules --------------------------------------------------------

def newline_of(text: str) -> str:
    return "\r\n" if "\r\n" in text else "\n"


def get_value(text: str, name: str, default: str | None) -> str | None:
    match = re.search(r"(?m)^[ \t]*" + re.escape(name) + r"[ \t]*=(?P<value>[^#\r\n]*)", text)
    if match:
        value = match.group("value").strip().strip('"')
        if value:
            return value
    return default


def has_setting(text: str, name: str) -> bool:
    return re.search(r"(?m)^[ \t]*" + re.escape(name) + r"[ \t]*=", text) is not None


def set_value(text: str, name: str, value: str) -> str:
    pattern = re.compile(r"(?m)^[ \t]*" + re.escape(name) + r"[ \t]*=[^\r\n]*")
    replacement = f"{name} = {value}"
    if pattern.search(text):
        return pattern.sub(lambda _: replacement, text, count=1)
    newline = newline_of(text)
    trimmed = text.rstrip("\r\n")
    return f"{trimmed}{newline}{replacement}{newline}" if trimmed else f"{replacement}{newline}"


def remove_value(text: str, name: str) -> str:
    return re.sub(r"(?m)^[ \t]*" + re.escape(name) + r"[ \t]*=[^\r\n]*(?:\r?\n|$)", "", text)


def quote_string(value: str) -> str:
    cleaned = "".join(c for c in value if c not in ('"', "\\", "\r", "\n"))
    return f'"{cleaned}"'


def read_config(path: Path) -> str:
    # utf-8-sig: a byte-order mark is not part of the first setting's name.
    # Bytes, not text mode: universal newlines would turn CRLF into LF.
    return path.read_bytes().decode("utf-8-sig") if path.is_file() else ""


def write_config(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    try:
        temporary.write_bytes((text.rstrip("\r\n") + newline_of(text)).encode("utf-8"))
        os.replace(temporary, path)
    finally:
        if temporary.exists():
            temporary.unlink()


def backup_config(path: Path) -> str | None:
    if not path.is_file():
        return None
    directory = path.parent / "backups"
    directory.mkdir(parents=True, exist_ok=True)
    now = datetime.now(timezone.utc)
    stamp = now.strftime("%Y%m%dT%H%M%S") + f"{now.microsecond // 1000:03d}Z"
    destination = directory / f"lavender_shift-{stamp}.toml"
    while destination.exists():
        # Two backups in the same millisecond keep both.
        destination = directory / f"lavender_shift-{stamp}-{uuid.uuid4().hex[:6]}.toml"
    shutil.copy2(path, destination)
    return str(destination)


# --- Defaults and presets ---------------------------------------------------------

DEFAULT_CONFIG = """\
# Lavender Shift host configuration, written by the launcher and in-game menu (F6).
# Increment lavender_config_schema only with an explicit migration.
lavender_config_schema = 31
input_backend = "sdl"
hid_mappings_file = "gamecontrollerdb.txt"
mnk_mode = true
keybind_a = "Space,Return,LMB"
keybind_b = "E,Backspace"
keybind_x = "Q"
keybind_y = "R"
keybind_left_trigger = "S"
keybind_right_trigger = "W"
keybind_left_shoulder = "Z"
keybind_right_shoulder = "C"
keybind_lstick_up = "Up"
keybind_lstick_down = "Down"
keybind_lstick_left = "A,Left"
keybind_lstick_right = "D,Right"
keybind_lstick_press = "F"
keybind_rstick_up = "I"
keybind_rstick_down = "K"
keybind_rstick_left = "J"
keybind_rstick_right = "L"
keybind_rstick_press = "V"
keybind_dpad_up = "Shift+Up"
keybind_dpad_down = "Shift+Down"
keybind_dpad_left = "Shift+Left"
keybind_dpad_right = "Shift+Right"
keybind_back = "Tab,M"
keybind_start = "Escape"
d3d12_allow_variable_refresh_rate_and_tearing = false
gpu_backend = "vulkan"
gpu_record_thread = true
vsync = true
host_present_fps_limit = 0
host_present_sleep_spin = true
lavender_frame_rate = "display"
lavender_skip_intro_movies = true
lavender_windows_hdr = false
lavender_hor_plus = false
lavender_save_backups = true
lavender_dlc_treasure_map = true
lavender_dlc_fast_travel_anywhere = true
lavender_native_renderer = "native"
lavender_native_renderer_quality = 4
lavender_native_renderer_bypass_stage = 4
lavender_native_audio = true
display_mode = "borderless"
present_vsync_mode = "auto"
lavender_native_target_width = 0
lavender_native_target_height = 0
xma_relaxed_padding_admission = false
anisotropic_override = -1
present_effect = "bilinear"
swap_post_effect = "none"
disable_bloom = false
disable_motion_blur = false
disable_depth_of_field = false
fh1_msaa_single_sample = true
draw_resolution_scale_x = 1
draw_resolution_scale_y = 1
clear_memory_page_state = false"""

# The keys configurations had through schema 28 (src/config/default_keys.h).
SCHEMA_28_KEYS = {
    "keybind_a": "LMB,Space", "keybind_b": "Quote,Backspace", "keybind_x": "L",
    "keybind_y": "P", "keybind_left_trigger": "Q,I", "keybind_right_trigger": "E,O",
    "keybind_left_shoulder": "1", "keybind_right_shoulder": "3", "keybind_lstick_up": "W",
    "keybind_lstick_down": "S", "keybind_lstick_left": "A", "keybind_lstick_right": "D",
    "keybind_lstick_press": "F", "keybind_rstick_up": "Up", "keybind_rstick_down": "Down",
    "keybind_rstick_left": "Left", "keybind_rstick_right": "Right", "keybind_rstick_press": "K",
    "keybind_dpad_up": "Shift+Up", "keybind_dpad_down": "Shift+Down",
    "keybind_dpad_left": "Shift+Left", "keybind_dpad_right": "Shift+Right",
    "keybind_back": "Z,Tab", "keybind_start": "Return",
}

RETIRED_SETTINGS = (
    "occlusion_query",
    "zpd_end_policy",
    "zpd_end_fallback",
)

# In-game Xenos presets (src/ui/settings_menu.cpp) plus low-spec/hardware tiers.
GAME_PRESETS = {
    "console": {
        "draw_resolution_scale_x": "1", "draw_resolution_scale_y": "1",
        "present_effect": '"bilinear"', "fh1_msaa_single_sample": "false",
        "fh1_msaa_2x": "false", "vulkan_texture_max_size": "0",
        "lavender_frame_rate": '"30"', "host_present_fps_limit": "0",
    },
    "low_spec": {
        "draw_resolution_scale_x": "1", "draw_resolution_scale_y": "1",
        "present_effect": '"bilinear"', "fh1_msaa_single_sample": "true",
        "fh1_msaa_2x": "false", "vulkan_texture_max_size": "0",
        "anisotropic_override": "-1", "swap_post_effect": '"none"',
        "swap_morphological_aa": "false", "host_present_fps_limit": "0",
    },
    "performance": {
        "draw_resolution_scale_x": "1", "draw_resolution_scale_y": "1",
        "present_effect": '"fsr"', "fh1_msaa_single_sample": "false",
        "fh1_msaa_2x": "false", "vulkan_texture_max_size": "0",
        "host_present_fps_limit": "0",
    },
    "quality": {
        "draw_resolution_scale_x": "2", "draw_resolution_scale_y": "2",
        "present_effect": '"bilinear"', "fh1_msaa_single_sample": "false",
        "fh1_msaa_2x": "false", "vulkan_texture_max_size": "0",
        "host_present_fps_limit": "0",
    },
    "ultra_low_30": {
        "draw_resolution_scale_x": "1", "draw_resolution_scale_y": "1",
        "present_effect": '"bilinear"', "fh1_msaa_single_sample": "true",
        "host_present_fps_limit": "0", "lavender_frame_rate": '"30"',
        "anisotropic_override": "-1", "swap_post_effect": '"none"',
        "lavender_shadows": "false", "lavender_env_map_rate": "0.25",
    },
    "low_spec_60": {
        "draw_resolution_scale_x": "1", "draw_resolution_scale_y": "1",
        "present_effect": '"bilinear"', "fh1_msaa_single_sample": "true",
        "host_present_fps_limit": "0", "lavender_frame_rate": '"60"',
        "anisotropic_override": "-1", "swap_post_effect": '"none"',
        "lavender_shadows": "true", "lavender_env_map_rate": "1.0",
    },
    "balanced_40": {
        "draw_resolution_scale_x": "1", "draw_resolution_scale_y": "1",
        "present_effect": '"bilinear"', "fh1_msaa_single_sample": "true",
        "host_present_fps_limit": "0", "lavender_frame_rate": '"40"',
        "anisotropic_override": "-1", "swap_post_effect": '"none"',
        "lavender_shadows": "true", "lavender_env_map_rate": "1.0",
    },
    "performance_120": {
        "draw_resolution_scale_x": "1", "draw_resolution_scale_y": "1",
        "present_effect": '"fsr"', "fh1_msaa_single_sample": "true",
        "host_present_fps_limit": "0", "lavender_frame_rate": '"120"',
        "lavender_shadows": "true", "lavender_env_map_rate": "1.0",
    },
    "quality_60": {
        "draw_resolution_scale_x": "2", "draw_resolution_scale_y": "2",
        "present_effect": '"bilinear"', "fh1_msaa_single_sample": "false",
        "host_present_fps_limit": "0", "lavender_frame_rate": '"60"',
        "lavender_shadows": "true", "lavender_env_map_rate": "1.0",
    },
}

PRESET_DEFAULTS = {
    "present_effect": '"bilinear"', "fh1_msaa_single_sample": "false",
    "fh1_msaa_2x": "false", "vulkan_texture_max_size": "0",
    "host_present_fps_limit": "0", "anisotropic_override": "-1",
    "swap_post_effect": '"none"', "swap_morphological_aa": "false",
    "lavender_frame_rate": '"display"', "draw_resolution_scale_x": "1",
    "draw_resolution_scale_y": "1", "lavender_shadows": "true",
    "lavender_env_map_rate": "1.0",
}

_SHADER_MATH = ("spirv_specialize_texture_signs", "spirv_fast_pixel_math",
                "spirv_implicit_lod_2d")
if common.WINDOWS:
    for _preset, _settings in GAME_PRESETS.items():
        _on = _preset in ("low_spec", "ultra_low_30", "low_spec_60", "balanced_40")
        _settings.update({name: "true" if _on else "false" for name in _SHADER_MATH})
    PRESET_DEFAULTS.update({name: "false" for name in _SHADER_MATH})

ANISOTROPY_TO_OVERRIDE = {0: -1, 4: 3, 8: 4, 16: 5}
OVERRIDE_TO_ANISOTROPY = {3: 4, 4: 8, 5: 16}


def to_int(value: str | None) -> int:
    text = (value or "0").strip()
    try:
        return int(text)
    except ValueError:
        return int(round(float(text)))


def default_config() -> str:
    """The defaults in the platform's line ending."""
    if not common.WINDOWS:
        return DEFAULT_CONFIG
    text = DEFAULT_CONFIG + "".join(f"\n{name} = true" for name in _SHADER_MATH)
    return text.replace("\n", "\r\n")


def game_preset_of(text: str) -> str:
    """The in-game preset the file matches, as the settings screen shows it."""
    for name, settings in GAME_PRESETS.items():
        if all((get_value(text, key, PRESET_DEFAULTS[key]) or "").strip('"').lower() ==
               value.strip('"').lower() for key, value in settings.items()):
            return name
    return "custom"


def schema_of(text: str) -> int:
    match = re.search(r"(?m)^\s*lavender_config_schema\s*=\s*(?P<value>[0-9]+)\s*(?:#.*)?$",
                      text)
    return int(match.group("value")) if match else SCHEMA


def settings_result(text: str, config: Path, backup: str | None, operation: str) -> dict:
    def flag(name: str, default: str) -> bool:
        return (get_value(text, name, default) or default).lower() == "true"

    resolution_scale = to_int(get_value(text, "draw_resolution_scale_x", "1"))
    vsync = flag("vsync", "true")
    if resolution_scale == 2:
        preset = "experimental_2x"
    elif resolution_scale == 3:
        preset = "experimental_3x"
    elif resolution_scale == 1 and vsync:
        preset = "shipping_1x"
    else:
        preset = "custom"
    return {
        "schema": "lavender-shift.graphics-settings.v2",
        "operation": operation.lower(),
        "config_path": str(config),
        "backup_path": backup,
        "settings": {
            "anisotropy": OVERRIDE_TO_ANISOTROPY.get(
                to_int(get_value(text, "anisotropic_override", "-1")), 0),
            "post_effect": get_value(text, "swap_post_effect", "none"),
            "disable_bloom": flag("disable_bloom", "false"),
            "disable_motion_blur": flag("disable_motion_blur", "false"),
            "disable_depth_of_field": flag("disable_depth_of_field", "false"),
            "preset": preset,
            "game_preset": game_preset_of(text),
            "resolution_scale": resolution_scale,
            "graphics_api": "vulkan",
            "output_scaling": (get_value(text, "present_effect", '"bilinear"') or "")
                              .strip('"').lower(),
            "fullscreen": flag("fullscreen", "true"),
            "monitor": to_int(get_value(text, "monitor", "0")),
            "window_width": to_int(get_value(text, "window_width", "0")),
            "window_height": to_int(get_value(text, "window_height", "0")),
            "letterbox": flag("present_letterbox", "true"),
            "treasure_map": flag("lavender_dlc_treasure_map", "true"),
            "fast_travel_anywhere": flag("lavender_dlc_fast_travel_anywhere", "true"),
            "clear_memory_page_state": flag("clear_memory_page_state", "false"),
            "vsync": vsync,
            "host_present_fps_limit": to_int(get_value(text, "host_present_fps_limit", "0")),
            "frame_rate": (get_value(text, "lavender_frame_rate", '"display"') or "display")
                          .strip('"').lower(),
            "host_present_sleep_spin": flag("host_present_sleep_spin", "true"),
            "native_renderer": (get_value(text, "lavender_native_renderer", '"native"') or "")
                               .strip('"').lower(),
            "native_quality": to_int(get_value(text, "lavender_native_renderer_quality", "4")),
            "native_bypass_stage": to_int(
                get_value(text, "lavender_native_renderer_bypass_stage", "4")),
            "native_audio": flag("lavender_native_audio", "true"),
            "display_mode": (get_value(text, "display_mode", '"borderless"') or "")
                            .strip('"').lower(),
            "present_vsync_mode": (get_value(text, "present_vsync_mode", '"auto"') or "")
                                  .strip('"').lower(),
            "native_target_width": to_int(get_value(text, "lavender_native_target_width", "0")),
            "native_target_height": to_int(get_value(text, "lavender_native_target_height", "0")),
            "skip_intro_movies": flag("lavender_skip_intro_movies", "true"),
            "windows_hdr": flag("lavender_windows_hdr", "false"),
            "hor_plus": flag("lavender_hor_plus", "false"),
            "save_backups": flag("lavender_save_backups", "true"),
            "sync_folder": get_value(text, "lavender_sync_folder", "") or "",
            "music": flag("lavender_music", "false"),
            "music_folder": get_value(text, "lavender_music_folder", "") or "",
            "music_shuffle": flag("lavender_music_shuffle", "false"),
            "music_volume": to_int(get_value(text, "lavender_music_volume", "80")),
        },
        "restart_required": operation.lower() != "get",
    }


def check_schema(text: str, what: str = "Unsupported host configuration schema") -> None:
    schema = schema_of(text)
    if schema < 1 or schema > SCHEMA:
        raise common.CommandError(f"{what}: {schema}")


def apply_settings(text: str, options: dict) -> str:
    """Apply: migrate to the current schema, then write only the options
    passed (a None value is an option not passed)."""
    schema = schema_of(text)
    for retired in RETIRED_SETTINGS:
        text = remove_value(text, retired)
    if schema < 26:
        text = set_value(text, "clear_memory_page_state", "false")
    text = set_value(text, "gpu_backend", '"vulkan"')
    text = set_value(text, "gpu_record_thread", "true")
    if schema < 29:
        for key, value in SCHEMA_28_KEYS.items():
            if not has_setting(text, key):
                text = set_value(text, key, f'"{value}"')
    if schema < 30:
        text = set_value(text, "host_present_fps_limit", "0")
    text = set_value(text, "lavender_config_schema", str(SCHEMA))
    if not has_setting(text, "xma_relaxed_padding_admission"):
        text = set_value(text, "xma_relaxed_padding_admission", "false")
    resolution = {"shipping_1x": 1, "experimental_2x": 2, "experimental_3x": 3}.get(
        options.get("preset") or "custom")
    if resolution is None and options.get("resolution_scale") is not None:
        resolution = options["resolution_scale"]
    if resolution is not None:
        text = set_value(text, "draw_resolution_scale_x", str(resolution))
        text = set_value(text, "draw_resolution_scale_y", str(resolution))
    if options.get("treasure_map") is not None:
        text = set_value(text, "lavender_dlc_treasure_map", options["treasure_map"])
    if options.get("fast_travel_anywhere") is not None:
        text = set_value(text, "lavender_dlc_fast_travel_anywhere",
                         options["fast_travel_anywhere"])
    if options.get("output_scaling") is not None:
        text = set_value(text, "present_effect", f'"{options["output_scaling"]}"')
    if options.get("anisotropy") is not None:
        text = set_value(text, "anisotropic_override",
                         str(ANISOTROPY_TO_OVERRIDE[options["anisotropy"]]))
    if options.get("post_effect") is not None:
        text = set_value(text, "swap_post_effect", f'"{options["post_effect"]}"')
    for option, key in (("disable_bloom", "disable_bloom"),
                        ("disable_motion_blur", "disable_motion_blur"),
                        ("disable_depth_of_field", "disable_depth_of_field"),
                        ("skip_intro_movies", "lavender_skip_intro_movies"),
                        ("windows_hdr", "lavender_windows_hdr"),
                        ("hor_plus", "lavender_hor_plus"),
                        ("save_backups", "lavender_save_backups"),
                        ("music", "lavender_music"),
                        ("music_shuffle", "lavender_music_shuffle")):
        if options.get(option) is not None:
            text = set_value(text, key, options[option])
    if options.get("presentation_fps") is not None:
        text = set_value(text, "host_present_fps_limit", str(options["presentation_fps"]))
    if options.get("frame_rate") is not None:
        text = set_value(text, "lavender_frame_rate", quote_string(str(options["frame_rate"])))
    if options.get("native_renderer") is not None:
        text = set_value(text, "lavender_native_renderer", f'"{options["native_renderer"]}"')
    if options.get("native_quality") is not None:
        text = set_value(text, "lavender_native_renderer_quality",
                         str(options["native_quality"]))
    if options.get("native_bypass_stage") is not None:
        text = set_value(text, "lavender_native_renderer_bypass_stage",
                         str(options["native_bypass_stage"]))
    if options.get("native_audio") is not None:
        text = set_value(text, "lavender_native_audio", options["native_audio"])
    if options.get("display_mode") is not None:
        mode = options["display_mode"]
        text = set_value(text, "display_mode", f'"{mode}"')
        text = set_value(text, "fullscreen", "false" if mode == "windowed" else "true")
    if options.get("present_vsync_mode") is not None:
        vmode = options["present_vsync_mode"]
        text = set_value(text, "present_vsync_mode", f'"{vmode}"')
        if vmode in ("off", "adaptive"):
            text = set_value(text, "vsync", "false")
        elif vmode in ("on", "mailbox"):
            text = set_value(text, "vsync", "true")
    if options.get("native_target_width") is not None:
        text = set_value(text, "lavender_native_target_width",
                         str(options["native_target_width"]))
    if options.get("native_target_height") is not None:
        text = set_value(text, "lavender_native_target_height",
                         str(options["native_target_height"]))
    if options.get("sync_folder") is not None:
        text = set_value(text, "lavender_sync_folder", quote_string(options["sync_folder"]))
    if options.get("music_folder") is not None:
        text = set_value(text, "lavender_music_folder", quote_string(options["music_folder"]))
    if options.get("music_volume") is not None:
        text = set_value(text, "lavender_music_volume", str(options["music_volume"]))
    if options.get("vsync") is not None:
        text = set_value(text, "vsync", options["vsync"])
    if options.get("game_preset"):
        for key, value in GAME_PRESETS[options["game_preset"]].items():
            text = set_value(text, key, value)
    return set_value(text, "host_present_sleep_spin", "true")


def run(args: argparse.Namespace) -> dict:
    state = common.state_root(args.state_root)
    directory = state / "config"
    config = directory / CONFIG_NAME
    backups = directory / "backups"
    directory.mkdir(parents=True, exist_ok=True)
    action = args.config_command
    backup = None
    if action == "get":
        text = read_config(config) if config.is_file() else default_config()
        check_schema(text)
    elif action == "reset":
        backup = backup_config(config)
        text = default_config()
        write_config(config, text)
    elif action == "restore":
        candidates = sorted(backups.glob("lavender_shift-*.toml"),
                            key=lambda path: path.stat().st_mtime_ns,
                            reverse=True) if backups.is_dir() else []
        candidates = [path for path in candidates if path.is_file()]
        if not candidates:
            raise common.CommandError("No runtime-settings backup is available.")
        source = candidates[0]
        backup = backup_config(config)
        text = read_config(source)
        check_schema(text, "Backup uses unsupported schema")
        write_config(config, text)
    else:
        text = read_config(config) if config.is_file() else default_config()
        check_schema(text)
        if action == "treasure-map":
            options = {"treasure_map": "true" if args.state == "on" else "false"}
        else:
            options = {name: getattr(args, name) for name in (
                "anisotropy", "post_effect", "resolution_scale", "output_scaling",
                "treasure_map", "fast_travel_anywhere", "preset", "game_preset",
                "presentation_fps", "frame_rate", "disable_bloom", "disable_motion_blur",
                "disable_depth_of_field", "native_renderer", "native_quality",
                "native_bypass_stage", "native_audio", "display_mode", "present_vsync_mode",
                "native_target_width", "native_target_height", "skip_intro_movies",
                "windows_hdr", "hor_plus", "save_backups", "sync_folder",
                "music", "music_folder", "music_shuffle", "music_volume", "vsync")}
        backup = backup_config(config)
        text = apply_settings(text, options)
        write_config(config, text)
    operation = {"treasure-map": "apply"}.get(action, action)
    return settings_result(text, config, backup, operation)


def add_parser(commands) -> None:
    parser = commands.add_parser("config", help="the launcher's runtime settings")
    sub = parser.add_subparsers(dest="config_command", required=True)
    sub.add_parser("get", help="show the settings")
    sub.add_parser("reset", help="back up the settings file and write the defaults")
    sub.add_parser("restore", help="restore the newest settings backup")
    treasure = sub.add_parser("treasure-map", help="turn the Treasure Map DLC on or off")
    treasure.add_argument("state", choices=("on", "off"))
    apply = sub.add_parser("apply", help="write the settings passed")
    booleans = ("true", "false")
    apply.add_argument("--anisotropy", type=int, choices=(0, 4, 8, 16))
    apply.add_argument("--post-effect", choices=("none", "fxaa", "fxaa_extreme"))
    apply.add_argument("--resolution-scale", type=int, choices=(1, 2, 3, 4))
    apply.add_argument("--graphics-api", choices=("vulkan",))
    apply.add_argument("--output-scaling",
                       choices=("bilinear", "cas", "fsr", "fsr2", "fsr3", "dlss", "taa", "sgsr2"))
    apply.add_argument("--treasure-map", choices=booleans)
    apply.add_argument("--fast-travel-anywhere", choices=booleans)
    apply.add_argument("--preset", choices=("custom", "shipping_1x", "experimental_2x",
                                            "experimental_3x"))
    apply.add_argument("--game-preset", choices=tuple(GAME_PRESETS))
    apply.add_argument("--presentation-fps", type=int, choices=(0, 30, 60, 120, 144, 240))
    apply.add_argument("--frame-rate",
                       help="lavender_frame_rate: display, unlocked, or an integer FPS limit")
    apply.add_argument("--disable-bloom", choices=booleans)
    apply.add_argument("--disable-motion-blur", choices=booleans)
    apply.add_argument("--disable-depth-of-field", choices=booleans)
    apply.add_argument("--native-renderer", choices=("native", "xenos"))
    apply.add_argument("--native-quality", type=int, choices=(0, 1, 2, 3, 4, 5))
    apply.add_argument("--native-bypass-stage", type=int, choices=(1, 2, 3, 4))
    apply.add_argument("--native-audio", choices=booleans)
    apply.add_argument("--display-mode", choices=("borderless", "fullscreen", "windowed"))
    apply.add_argument("--present-vsync-mode", choices=("auto", "off", "on", "mailbox", "adaptive"))
    apply.add_argument("--native-target-width", type=int)
    apply.add_argument("--native-target-height", type=int)
    apply.add_argument("--skip-intro-movies", choices=booleans)
    apply.add_argument("--windows-hdr", choices=booleans)
    apply.add_argument("--hor-plus", choices=booleans)
    apply.add_argument("--save-backups", choices=booleans)
    apply.add_argument("--sync-folder", help="shared save sync folder path (empty disables)")
    apply.add_argument("--music", choices=booleans)
    apply.add_argument("--music-folder", help="custom music folder path")
    apply.add_argument("--music-shuffle", choices=booleans)
    apply.add_argument("--music-volume", type=int, choices=range(0, 101), metavar="0-100")
    apply.add_argument("--vsync", choices=booleans)
    for action in sub.choices.values():
        action.add_argument("--state-root", type=Path)
        action.add_argument("--json", action="store_true")


def main(args: argparse.Namespace) -> int:
    return common.run_command(run, args)
