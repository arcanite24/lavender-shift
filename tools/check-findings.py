#!/usr/bin/env python3
"""Validate docs/findings/*.toml schema, required fields, hex formatting, and duplicates."""

from __future__ import annotations

import argparse
import pathlib
import re
import sys
import tomllib


ALLOWED_KEYS = frozenset({
    "id",
    "group",
    "v2",
    "base",
    "fh1_v4",
    "name",
    "what",
    "how",
    "confidence",
    "note",
    "negative",
    "issue",
    "source",
})
REQUIRED_FIELDS = ("group", "name", "what", "how", "confidence", "source")
VALID_CONFIDENCE = frozenset({"confirmed", "probable", "guess"})
ADDRESS_FIELDS = ("v2", "fh1_v4", "base")

HEX_TOKEN_RE = re.compile(r"\b0[xX][0-9A-Za-z]+\b")
VALID_HEX_RE = re.compile(r"^0x[0-9A-Fa-f]+$")
SUB_TOKEN_RE = re.compile(r"\bsub_[0-9A-Za-z]+\b")
VALID_SUB_RE = re.compile(r"^sub_[0-9A-Fa-f]{8}$")
SLUG_NON_ALNUM_RE = re.compile(r"[^a-z0-9]+")


def _slugify(text: str) -> str:
    return SLUG_NON_ALNUM_RE.sub("-", text.strip().lower()).strip("-")


def validate_findings_dir(findings_dir: pathlib.Path) -> tuple[list[str], int, int]:
    """Return (errors, file_count, finding_count)."""
    errors: list[str] = []
    if not findings_dir.is_dir():
        return ([f"findings directory not found: {findings_dir}"], 0, 0)

    toml_files = sorted(findings_dir.glob("*.toml"))
    if not toml_files:
        return ([f"no *.toml files found under {findings_dir}"], 0, 0)

    global_group_names: dict[tuple[str, str], str] = {}
    total_findings = 0

    for path in toml_files:
        try:
            data = tomllib.loads(path.read_text(encoding="utf-8"))
        except (OSError, tomllib.TOMLDecodeError, UnicodeError) as exc:
            errors.append(f"{path.name}: failed to parse TOML: {exc}")
            continue

        unexpected_top = set(data.keys()) - {"finding"}
        if unexpected_top:
            errors.append(f"{path.name}: unexpected top-level keys: {sorted(unexpected_top)}")

        findings = data.get("finding")
        if not isinstance(findings, list) or not findings:
            errors.append(f"{path.name}: must contain at least one [[finding]] entry")
            continue

        seen_ids: set[str] = set()
        for idx, raw in enumerate(findings, start=1):
            total_findings += 1
            where = f"{path.name} finding #{idx}"
            if not isinstance(raw, dict):
                errors.append(f"{where}: entry must be a table")
                continue

            unknown = set(raw.keys()) - ALLOWED_KEYS
            if unknown:
                errors.append(f"{where}: unknown keys {sorted(unknown)}")

            for field in REQUIRED_FIELDS:
                val = raw.get(field)
                if not isinstance(val, str) or not val.strip():
                    errors.append(f"{where}: missing or empty required string field {field!r}")

            for opt_str in ("id", "v2", "base", "fh1_v4", "note", "issue"):
                if opt_str in raw and not isinstance(raw[opt_str], str):
                    errors.append(f"{where}: field {opt_str!r} must be a string")

            if "negative" in raw and not isinstance(raw["negative"], bool):
                errors.append(f"{where}: field 'negative' must be a boolean")

            confidence = raw.get("confidence")
            if isinstance(confidence, str) and confidence not in VALID_CONFIDENCE:
                errors.append(
                    f"{where}: invalid confidence {confidence!r} "
                    f"(expected one of {sorted(VALID_CONFIDENCE)})"
                )

            name_str = raw.get("name", "") if isinstance(raw.get("name"), str) else ""
            group_str = raw.get("group", "") if isinstance(raw.get("group"), str) else ""
            ident = raw.get("id") if isinstance(raw.get("id"), str) and raw.get("id").strip() else _slugify(name_str)
            if ident:
                if ident in seen_ids:
                    errors.append(f"{where}: duplicate id/slug {ident!r} within {path.name}")
                seen_ids.add(ident)

            if group_str.strip() and name_str.strip():
                gkey = (group_str.strip().lower(), name_str.strip().lower())
                if gkey in global_group_names:
                    errors.append(
                        f"{where}: duplicate (group, name) {gkey!r} "
                        f"(already defined in {global_group_names[gkey]})"
                    )
                else:
                    global_group_names[gkey] = where

            for field in ADDRESS_FIELDS:
                val = raw.get(field)
                if not isinstance(val, str) or not val.strip():
                    continue
                for match in HEX_TOKEN_RE.finditer(val):
                    token = match.group(0)
                    if not VALID_HEX_RE.fullmatch(token):
                        errors.append(
                            f"{where}: malformed hex literal {token!r} in field {field!r}"
                        )
                for match in SUB_TOKEN_RE.finditer(val):
                    token = match.group(0)
                    if not VALID_SUB_RE.fullmatch(token):
                        errors.append(
                            f"{where}: malformed sub_ address {token!r} in field {field!r}"
                        )

    return (errors, len(toml_files), total_findings)


def main(argv: list[str] | None = None) -> int:
    root = pathlib.Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--findings-dir",
        type=pathlib.Path,
        default=root / "docs" / "findings",
        help="Directory containing findings *.toml files",
    )
    args = parser.parse_args(argv)
    errors, file_count, finding_count = validate_findings_dir(args.findings_dir)
    if errors:
        for error in errors:
            print(f"error: {error}", file=sys.stderr)
        return 1
    print(f"Findings valid: {finding_count} entries across {file_count} files.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
