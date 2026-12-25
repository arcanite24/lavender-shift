#!/usr/bin/env python3
"""Snapshot a Lavender Shift FH2 save into a pinned, read-only render-test seed.

Copies `user` and `config` (and optional shader cache files if present) so
scripted routes always start from the exact same game state while live saves
under `.local/user` are never touched.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path


SEED_ROOT = Path(".local/render-seeds")


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest().upper()


def game_running() -> bool:
    if sys.platform != "win32":
        return False
    listing = subprocess.run(
        ["tasklist", "/FI", "IMAGENAME eq lavender_shift.exe", "/NH"],
        capture_output=True,
        text=True,
        check=False,
    )
    return "lavender_shift.exe" in listing.stdout


def create_seed(source: Path, destination: Path, note: str = "") -> dict:
    source = source.resolve()
    user_dir = source / "user" if (source / "user").is_dir() else source
    profiles = sorted(user_dir.glob("**/ForzaProfile/ForzaProfile"))
    if not profiles:
        raise ValueError(f"no FH2 ForzaProfile below {user_dir}")
    if destination.exists():
        raise ValueError(f"refusing to overwrite existing seed: {destination}")

    destination.mkdir(parents=True)
    try:
        shutil.copytree(user_dir, destination / "user")
        config_src = user_dir / "config"
        if not config_src.is_dir() and (source / "config").is_dir():
            shutil.copytree(source / "config", destination / "config")
        cache_src = user_dir / "cache"
        if cache_src.is_dir() and (destination / "user" / "cache").is_dir():
            pass
        manifest = {
            "schema": "lavender-shift.render-seed.v1",
            "created_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "source": str(source),
            "note": note,
            "profiles": {
                str(path.relative_to(user_dir)).replace("\\", "/"): sha256(path)
                for path in profiles
            },
        }
        for relative, digest in manifest["profiles"].items():
            if sha256(destination / "user" / relative) != digest:
                raise RuntimeError(f"profile changed while copying: {relative}")
        (destination / "seed.json").write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
        )
    except BaseException:
        shutil.rmtree(destination, ignore_errors=True)
        raise
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("name", help="seed directory name under .local/render-seeds")
    parser.add_argument(
        "--state-root",
        type=Path,
        required=True,
        help="directory holding `user/` (e.g. `.local`) whose save to snapshot",
    )
    parser.add_argument("--note", default="", help="where the save stands")
    args = parser.parse_args()
    if game_running():
        print("Lavender Shift is running; close it so the save is consistent.", file=sys.stderr)
        return 1
    manifest = create_seed(args.state_root, SEED_ROOT / args.name, args.note)
    print(json.dumps({"seed": str((SEED_ROOT / args.name).resolve()), **manifest}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
