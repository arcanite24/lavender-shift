#!/usr/bin/env python3
"""Owned Forza Horizon 2 (4D530AA4) DLC on every OS: import, enable and disable.

  lavender.py dlc status [--state-root DIR] [--json]
  lavender.py dlc import PATH [PATH ...] [--state-root DIR] [--json]
  lavender.py dlc enable PACKAGE_ID [--state-root DIR] [--game-root DIR] [--json]
  lavender.py dlc disable PACKAGE_ID [--state-root DIR] [--json]

PATH is a raw STFS package (LIVE/PIRS/CON ), a ZIP of packages, or a folder of
them; give several to import them in one batch. Folders and ZIPs are searched
at any depth, including ZIPs inside ZIPs. Each package is verified to target
Forza Horizon 2 (title ID 4D530AA4) before extraction; imported packages start
disabled under <state>/user-disabled/0000000000000000/4D530AA4/00000002/ and
are moved into <state>/user/0000000000000000/4D530AA4/00000002/ when enabled.

Prints one JSON object: {"result": "ok", "packages": [...], "enabled": N} with
each package's package_id, display_name, enabled, source, and status
(gameplay_unverified, missing, metadata_invalid, conflict, unmanaged); or
{"result": "error", "error": ...}.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import re
import shutil
import sys
import uuid
import zipfile
from pathlib import Path, PurePosixPath

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lavender_common as common  # noqa: E402
import lavender_setup as setup  # noqa: E402

TITLE_ID = common.TITLE_ID
TITLE_ID_INT = setup.FH2_TITLE_ID
CONTENT_TYPE_DLC = "00000002"
ACTIVE_REL = Path("user") / common.CONTENT_USER / TITLE_ID / CONTENT_TYPE_DLC
DISABLED_REL = Path("user-disabled") / common.CONTENT_USER / TITLE_ID / CONTENT_TYPE_DLC
METADATA_FILE = ".lavender-dlc.json"
CATALOG_PATH = common.ROOT / "config" / "supported-dlc.json"
STFS_MAGICS = (b"LIVE", b"PIRS", b"CON ")
PACKAGE_ID_RE = re.compile(r"^[0-9A-Fa-f]{16,64}$")


def load_catalog() -> dict[str, dict]:
    """Optional config/supported-dlc.json indexed by uppercase package_id."""
    if not CATALOG_PATH.is_file():
        return {}
    try:
        data = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
        entries = data.get("packages", []) if isinstance(data, dict) else []
        return {
            str(entry["package_id"]).upper(): entry
            for entry in entries
            if isinstance(entry, dict) and entry.get("package_id")
        }
    except (OSError, ValueError):
        return {}


def _package_id_from(name: str, digest: str, catalog: dict[str, dict]) -> str:
    stem = Path(name).name.upper()
    if stem in catalog:
        return stem
    for pkg_id, entry in catalog.items():
        if str(entry.get("sha256", "")).upper() == digest.upper():
            return pkg_id
    if PACKAGE_ID_RE.fullmatch(stem):
        return stem
    return digest[:42].upper()


def _display_name_from_stfs(data: bytes, fallback: str) -> str:
    # STFS display name sits at 0x411 as UTF-16BE (up to 0x80 bytes).
    if len(data) >= 0x491:
        raw = data[0x411:0x491]
        try:
            text = raw.decode("utf-16-be", errors="ignore").split("\x00", 1)[0].strip()
            if text and all(ord(c) >= 32 for c in text):
                return text
        except ValueError:
            pass
    return fallback


def _iter_stfs_blobs(source: Path) -> list[tuple[str, bytes]]:
    found: list[tuple[str, bytes]] = []

    def scan_zip_bytes(label: str, blob: bytes) -> None:
        with zipfile.ZipFile(io.BytesIO(blob)) as archive:
            for member in archive.infolist():
                if member.is_dir():
                    continue
                inner_name = member.filename.replace("\\", "/")
                inner = PurePosixPath(inner_name)
                if inner.is_absolute() or ".." in inner.parts:
                    raise common.CommandError("the ZIP holds an unsafe member path")
                data = archive.read(member)
                if data[:4] in STFS_MAGICS:
                    found.append((inner.name, data))
                elif data[:4] == b"PK\x03\x04":
                    scan_zip_bytes(inner.name, data)

    def scan_path(path: Path) -> None:
        if path.is_dir():
            for child in sorted(path.iterdir()):
                scan_path(child)
            return
        if not path.is_file():
            return
        with path.open("rb") as stream:
            head = stream.read(4)
        if head in STFS_MAGICS:
            found.append((path.name, path.read_bytes()))
        elif zipfile.is_zipfile(path):
            scan_zip_bytes(path.name, path.read_bytes())

    scan_path(source)
    return found


def _safe_relative(rel: str) -> Path:
    parts = [part for part in PurePosixPath(rel.replace("\\", "/")).parts if part not in ("", ".")]
    if not parts or any(part == ".." or ":" in part for part in parts):
        raise common.CommandError(f"unsafe file path inside DLC package: {rel}")
    return Path(*parts)


def import_packages(state: Path, sources: list[Path]) -> list[str]:
    catalog = load_catalog()
    blobs: list[tuple[str, bytes]] = []
    for source in sources:
        expanded = source.expanduser()
        if not expanded.exists():
            raise common.CommandError(f"{source} does not exist")
        blobs.extend(_iter_stfs_blobs(expanded.resolve()))
    if not blobs:
        raise common.CommandError("no Forza Horizon 2 STFS DLC packages found in the chosen path(s)")

    imported: list[str] = []
    active_root = state / ACTIVE_REL
    disabled_root = state / DISABLED_REL
    disabled_root.mkdir(parents=True, exist_ok=True)

    for filename, data in blobs:
        try:
            package = setup.Stfs(data)
        except setup.SetupError as error:
            raise common.CommandError(f"{filename}: {error}") from None
        if package.title_id != TITLE_ID_INT:
            raise common.CommandError(
                f"{filename} is for title {package.title_id:08X}, not Forza Horizon 2 ({TITLE_ID})")
        digest = hashlib.sha256(data).hexdigest().upper()
        pkg_id = _package_id_from(filename, digest, catalog)
        known = catalog.get(pkg_id, {})
        display_name = str(known.get("display_name")
                           or _display_name_from_stfs(data, filename))
        source_kind = str(known.get("source") or "official")

        if (active_root / pkg_id).exists():
            # Already enabled: refresh disabled staging isn't allowed over active.
            target_parent = active_root
        else:
            target_parent = disabled_root
        target_parent.mkdir(parents=True, exist_ok=True)
        target = target_parent / pkg_id
        staging = target_parent / f".{pkg_id}.import-{uuid.uuid4().hex}"
        staging.mkdir(parents=True)
        try:
            file_count = 0
            for entry in package.entries:
                rel = _safe_relative(entry["path"])
                dest = staging / rel
                if entry["directory"]:
                    dest.mkdir(parents=True, exist_ok=True)
                    continue
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(package.read(entry))
                file_count += 1
            metadata = {
                "schema_version": 1,
                "package_id": pkg_id,
                "display_name": display_name,
                "source": source_kind,
                "title_id": TITLE_ID,
                "content_type": f"{package.content_type:08X}",
                "sha256": digest,
                "file_count": file_count,
                "status": "gameplay_unverified",
            }
            if known.get("author"):
                metadata["author"] = str(known["author"])
            (staging / METADATA_FILE).write_text(
                json.dumps(metadata, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            if target.exists():
                shutil.rmtree(target)
            common.rename(staging, target)
            imported.append(pkg_id)
        finally:
            if staging.exists():
                shutil.rmtree(staging, ignore_errors=True)
    return imported


def _inspect_package(pkg_id: str, active_dir: Path, disabled_dir: Path,
                     catalog: dict[str, dict]) -> dict:
    has_active = active_dir.is_dir()
    has_disabled = disabled_dir.is_dir()
    known = catalog.get(pkg_id, {})
    display_name = str(known.get("display_name") or pkg_id)
    source_kind = str(known.get("source") or "official")

    if has_active and has_disabled:
        return {"package_id": pkg_id, "display_name": display_name, "enabled": True,
                "source": source_kind, "status": "conflict"}

    folder = active_dir if has_active else disabled_dir
    enabled = has_active
    meta_path = folder / METADATA_FILE
    files = [p for p in folder.rglob("*") if p.is_file() and p.name != METADATA_FILE]
    if not meta_path.is_file():
        return {"package_id": pkg_id, "display_name": display_name, "enabled": enabled,
                "source": source_kind, "status": "unmanaged" if files else "missing"}
    try:
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
        if not isinstance(meta, dict) or str(meta.get("package_id", "")).upper() != pkg_id:
            raise ValueError("package_id mismatch")
    except (OSError, ValueError):
        return {"package_id": pkg_id, "display_name": display_name, "enabled": enabled,
                "source": source_kind, "status": "metadata_invalid"}

    entry = {
        "package_id": pkg_id,
        "display_name": str(meta.get("display_name") or display_name),
        "enabled": enabled,
        "source": str(meta.get("source") or source_kind),
        "status": "missing" if not files and meta.get("file_count", 0) > 0
                  else str(meta.get("status") or "gameplay_unverified"),
    }
    if meta.get("author"):
        entry["author"] = str(meta["author"])
    return entry


def list_packages(state: Path) -> list[dict]:
    catalog = load_catalog()
    active_root = state / ACTIVE_REL
    disabled_root = state / DISABLED_REL
    ids: set[str] = set()
    for root in (active_root, disabled_root):
        if root.is_dir():
            for child in root.iterdir():
                if child.is_dir() and not child.name.startswith("."):
                    ids.add(child.name.upper())
    packages = []
    for pkg_id in sorted(ids):
        active_dir = common.child_ignoring_case(active_root, pkg_id) or (active_root / pkg_id)
        disabled_dir = common.child_ignoring_case(disabled_root, pkg_id) or (disabled_root / pkg_id)
        packages.append(_inspect_package(pkg_id, active_dir, disabled_dir, catalog))
    return packages


def set_enabled(state: Path, package_id: str, enable: bool) -> None:
    pkg_id = package_id.strip().upper()
    if not pkg_id or "/" in pkg_id or "\\" in pkg_id or ".." in pkg_id:
        raise common.CommandError(f"invalid package id: {package_id}")
    active_root = state / ACTIVE_REL
    disabled_root = state / DISABLED_REL
    active_dir = common.child_ignoring_case(active_root, pkg_id) or (active_root / pkg_id)
    disabled_dir = common.child_ignoring_case(disabled_root, pkg_id) or (disabled_root / pkg_id)
    if not active_dir.is_dir() and not disabled_dir.is_dir():
        raise common.CommandError(f"DLC package {pkg_id} is not imported")
    info = _inspect_package(pkg_id, active_dir, disabled_dir, load_catalog())
    if info["status"] == "conflict":
        raise common.CommandError(f"DLC package {pkg_id} exists in both enabled and disabled folders")
    if info["status"] == "unmanaged":
        raise common.CommandError(f"DLC package {pkg_id} was imported outside Lavender Shift")
    if enable:
        if info["status"] != "gameplay_unverified":
            raise common.CommandError(f"DLC package {pkg_id} cannot be enabled ({info['status']})")
        if not active_dir.is_dir():
            active_root.mkdir(parents=True, exist_ok=True)
            common.rename(disabled_dir, active_root / pkg_id)
    else:
        if not disabled_dir.is_dir():
            disabled_root.mkdir(parents=True, exist_ok=True)
            common.rename(active_dir, disabled_root / pkg_id)


def run(args: argparse.Namespace) -> dict:
    state = common.state_root(args.state_root)
    action = args.dlc_command
    notes: dict = {}
    if action != "status":
        common.require_game_closed("changing DLC")
    if action == "import":
        notes["imported"] = import_packages(state, args.path)
    elif action == "enable":
        set_enabled(state, args.package_id, True)
    elif action == "disable":
        set_enabled(state, args.package_id, False)
    packages = list_packages(state)
    return {
        "result": "ok",
        "packages": packages,
        "enabled": sum(1 for package in packages if package.get("enabled")),
        **notes,
    }


def add_parser(commands) -> None:
    parser = commands.add_parser("dlc", help="import and manage your FH2 DLC packages")
    sub = parser.add_subparsers(dest="dlc_command", required=True)
    sub.add_parser("status", help="list the imported packages")
    importing = sub.add_parser("import", help="verify and import STFS packages, ZIPs or folders")
    importing.add_argument("path", type=Path, nargs="+")
    for name, text in (("enable", "play with an imported package"),
                       ("disable", "play without an imported package")):
        action = sub.add_parser(name, help=text)
        action.add_argument("package_id")
        action.add_argument("--game-root", type=Path)
    for action in sub.choices.values():
        action.add_argument("--state-root", type=Path)
        action.add_argument("--json", action="store_true")


def main(args: argparse.Namespace) -> int:
    return common.run_command(run, args)
