#!/usr/bin/env python3
"""Build the Lavender Shift documentation site in site/pages into a static folder.

Pages are Markdown with a small front matter block. Links between pages are
written as relative .md links, so the sources also read cleanly on GitHub;
the build rewrites them to the site's URLs and validates every generated
internal link and anchor fragment.

Reverse-engineering findings are read directly from docs/findings/*.toml
(single source of truth, zero duplication), and the address index is generated
from docs/findings/*.toml, src/mod/fh2_symbols.inc, config/fh2-symbols.toml,
and config/analysis/default.toml.

    python site/build.py [--out site/_build]
"""

from __future__ import annotations

import argparse
import html
from html.parser import HTMLParser
import json
import os
import posixpath
import re
import shutil
import sys
import tomllib
import urllib.parse
import urllib.request
from dataclasses import dataclass
from pathlib import Path

import markdown
from markdown.extensions.toc import slugify

SITE = Path(__file__).resolve().parent
ROOT = SITE.parent
FINDINGS_DIR = ROOT / "docs" / "findings"
REPO = "arcanite24/lavender-shift"
REPO_URL = f"https://github.com/{REPO}"
BRANCH = "main"
SECTIONS = ["Start", "Playing", "Technical", "Internals", "Reverse engineering", "Project"]

STATIC_FROM_REPO = {
    "img/banner.png": ".github/lavender-shift-banner.png",
    "favicon.ico": "launcher/LavenderShift.Launcher/Branding/lavender-shift.ico",
}

DIAGRAM = re.compile(r"<p>\{\{diagram:([\w-]+)\|([^}]*)\}\}</p>")
FINDINGS = re.compile(r"<p>\{\{findings:([\w-]+)(?:/([^}]+))?\}\}</p>")
ADDRESSES = re.compile(r"<p>\{\{addresses:(\w+)\}\}</p>")
CONFIDENCE = {"confirmed": "Confirmed", "probable": "Probable", "guess": "Guess"}
FINDING_KEYS = {
    "id",
    "group",
    "v2",
    "fh1_v4",
    "base",
    "v4",
    "name",
    "what",
    "how",
    "confidence",
    "note",
    "negative",
    "issue",
    "source",
}
GUEST_ADDRESS = re.compile(r"\b(?:sub_|0x)?(8[23][0-9A-Fa-f]{6})\b")
MD_LINK = re.compile(r'href="(?!https?:|mailto:|#)([^"#]+?)\.md(#[^"]*)?"')


@dataclass
class Page:
    source: Path
    slug: str  # "" for the home page
    title: str
    section: str
    order: int
    description: str
    body: str

    @property
    def depth(self) -> int:
        return 0 if not self.slug else 1

    @property
    def output(self) -> Path:
        return Path(self.slug, "index.html") if self.slug else Path("index.html")


def read_page(path: Path) -> Page:
    text = path.read_text(encoding="utf-8")
    meta: dict[str, str] = {}
    if text.startswith("---\n") or text.startswith("---\r\n"):
        text = text.replace("\r\n", "\n")
        header, text = text[4:].split("\n---\n", 1)
        for line in header.splitlines():
            key, _, value = line.partition(":")
            meta[key.strip()] = value.strip()
    slug = "" if path.stem == "index" else path.stem
    section = meta.get("section", "Start")
    if section not in SECTIONS:
        raise SystemExit(f"{path.name}: unknown section {section!r}")
    return Page(
        path,
        slug,
        meta["title"],
        section,
        int(meta.get("order", "99")),
        meta.get("description", ""),
        text,
    )


def latest_release(offline: bool = False) -> dict | None:
    """The latest release's tag, date and launcher asset, or None offline."""
    if offline:
        return None
    request = urllib.request.Request(
        f"https://api.github.com/repos/{REPO}/releases/latest",
        headers={"Accept": "application/vnd.github+json"},
    )
    token = os.environ.get("GITHUB_TOKEN")
    if token:
        request.add_header("Authorization", f"Bearer {token}")
    try:
        with urllib.request.urlopen(request, timeout=5) as response:
            data = json.load(response)
    except (OSError, ValueError) as error:
        print(f"warning: latest release unavailable ({error}); building without it", file=sys.stderr)
        return None
    asset = next((a for a in data.get("assets", []) if a["name"].endswith(".zip")), None)
    return {
        "tag": data["tag_name"],
        "date": data["published_at"][:10],
        "url": data["html_url"],
        "asset": asset
        and {
            "name": asset["name"],
            "url": asset["browser_download_url"],
            "size": f"{asset['size'] / 1e6:.0f} MB",
        },
    }


def release_block(release: dict | None) -> str:
    latest = f"{REPO_URL}/releases/latest"
    if not release or not release["asset"]:
        return (
            f'<div class="release"><div class="release-main"><p class="release-label">Latest release</p>'
            f'<a class="button" href="{latest}">Download from GitHub Releases</a></div></div>'
        )
    asset = release["asset"]
    return f"""<div class="release">
  <div class="release-main">
    <p class="release-label">Latest release</p>
    <p class="release-version">{html.escape(release['tag'])} <span>{release['date']}</span></p>
  </div>
  <div class="release-actions">
    <a class="button" href="{asset['url']}">{html.escape(asset['name'])} <span>{asset['size']}</span></a>
    <a class="quiet-link" href="{release['url']}">Release notes</a>
    <a class="quiet-link" href="{REPO_URL}/releases">All releases</a>
  </div>
</div>"""


def channel_note(release: dict | None) -> str:
    newer = f"newer than {html.escape(release['tag'])}" if release else "on the active branch"
    return (
        f'<p class="channel-note">These docs follow the <code>{BRANCH}</code> branch '
        f"({newer}). The <a href=\"{REPO_URL}/releases/latest\">release notes</a> "
        f"list what the latest packaged release contains.</p>"
    )


CELL_STATES = {"yes": "Yes", "partly": "Partly", "not yet": "Not yet", "n/a": "—"}


def feature_cell(cell: str) -> str:
    """One platform cell: its state, then the note after the colon."""
    state, _, note = cell.partition(":")
    state = state.strip()
    if state not in CELL_STATES:
        raise SystemExit(f"features.toml: unknown state {state!r} in {cell!r}")
    note = note.strip().replace("|", r"\|")
    label = CELL_STATES[state]
    css = state.replace(" ", "-").replace("/", "")
    return f'<span class="state state-{css}">{label}</span>' + (f" {note}" if note else "")


def features_markdown() -> str:
    """The Features page's two tables, from site/features.toml."""
    data = tomllib.loads((SITE / "features.toml").read_text(encoding="utf-8"))
    platforms = data["platforms"]
    lines = [
        "## Compared with the original",
        "",
        "| Feature | Xbox 360 | Lavender Shift |",
        "| --- | --- | --- |",
    ]
    for row in data["original"]:
        lines.append(f"| [{row['feature']}]({row['link']}) | {row['xbox']} | {row['lavender']} |")
    lines += [
        "",
        "## By platform",
        "",
        "| Feature | " + " | ".join(platforms) + " |",
        "| --- |" + " --- |" * len(platforms),
    ]
    for row in data["platform"]:
        if len(row["cells"]) != len(platforms):
            raise SystemExit(f"features.toml: {row['feature']} needs {len(platforms)} cells")
        lines.append(
            f"| [{row['feature']}]({row['link']}) | "
            + " | ".join(feature_cell(c) for c in row["cells"])
            + " |"
        )
    return "\n".join(lines) + "\n"


@dataclass
class Finding:
    topic: str
    id: str
    group: str
    v2: str
    fh1_v4: str
    name: str
    what: str
    how: str
    confidence: str
    note: str
    negative: bool
    issue: str
    source: str
    page: str = ""  # page slug that shows it, set while building


def load_findings() -> dict[str, list[Finding]]:
    """Every record in docs/findings/<topic>.toml, validated."""
    topics: dict[str, list[Finding]] = {}
    for path in sorted(FINDINGS_DIR.glob("*.toml")):
        data = tomllib.loads(path.read_text(encoding="utf-8"))
        seen: set[str] = set()
        records = []
        for number, raw in enumerate(data.get("finding", []), 1):
            where = f"{path.relative_to(ROOT)} finding {number}"
            unknown = set(raw) - FINDING_KEYS
            if unknown:
                raise SystemExit(f"{where}: unknown keys {sorted(unknown)}")
            if not raw.get("name") or not raw.get("what"):
                raise SystemExit(f"{where}: needs a name and a what")
            confidence = raw.get("confidence", "")
            if confidence not in CONFIDENCE:
                raise SystemExit(f"{where}: confidence must be one of {list(CONFIDENCE)}")
            ident = raw.get("id") or slugify(raw["name"], "-")
            if ident in seen:
                raise SystemExit(f"{where}: duplicate id {ident!r}; give it an explicit id")
            seen.add(ident)
            v2_addr = raw.get("v2") or raw.get("base", "")
            fh1_ref = raw.get("fh1_v4") or raw.get("v4", "")
            records.append(
                Finding(
                    path.stem,
                    ident,
                    raw.get("group", ""),
                    v2_addr,
                    fh1_ref,
                    raw["name"],
                    raw["what"].strip(),
                    raw.get("how", "").strip(),
                    confidence,
                    raw.get("note", ""),
                    bool(raw.get("negative", False)),
                    raw.get("issue", ""),
                    raw.get("source", ""),
                )
            )
        topics[path.stem] = records
    return topics


def inline_markdown(text: str) -> str:
    rendered = markdown.markdown(text, extensions=["attr_list"])
    return re.sub(r"^<p>(.*)</p>$", r"\1", rendered.strip(), flags=re.S)


def issue_links(text: str) -> str:
    return re.sub(
        r"#(\d+)",
        lambda m: f'<a href="{REPO_URL}/issues/{m.group(1)}">#{m.group(1)}</a>',
        html.escape(text),
    )


def source_link(source: str) -> str:
    """'docs/X.md item; src/y.cpp Name' -> links to repo files on GitHub."""
    parts = []
    for part in (p.strip() for p in source.split(";")):
        path, _, rest = part.partition(" ")
        path, _, commit = path.partition("@")
        tail = f" {html.escape(rest)}" if rest else ""
        if re.fullmatch(r"[\w./-]+\.(md|toml|py|cpp|h|inc|json)", path) and (
            re.fullmatch(r"[0-9a-f]{7,40}", commit) or (not commit and (ROOT / path).exists())
        ):
            parts.append(
                f'<a href="{REPO_URL}/blob/{commit or BRANCH}/{path}">{html.escape(path)}</a>{tail}'
            )
        else:
            parts.append(html.escape(part))
    return "; ".join(p for p in parts if p)


def address_cell(text: str) -> str:
    parts = [p.strip() for p in re.split(r",\s*(?![^()]*\))", text) if p.strip()]
    return "<br>".join(f"<code>{html.escape(p)}</code>" for p in parts) if parts else "—"


def findings_html(records: list[Finding]) -> str:
    rows = []
    for f in records:
        confidence = f'<span class="conf conf-{f.confidence}">{CONFIDENCE[f.confidence]}</span>'
        if f.negative:
            confidence += ' <span class="conf conf-negative">Negative</span>'
        if f.note:
            confidence += f'<span class="conf-note">{inline_markdown(f.note)}</span>'
        details = [f"<strong>Established by</strong> {inline_markdown(f.how)}" if f.how else ""]
        if f.source:
            details.append(f"<strong>Detail</strong> {source_link(f.source)}")
        if f.issue:
            details.append(f"<strong>Issue</strong> {issue_links(f.issue)}")
        details = [d for d in details if d]
        fh1 = f'<span class="ref-label">FH1 v4</span>{address_cell(f.fh1_v4)}' if f.fh1_v4 else ""
        rows.append(
            f'<tr id="{f.topic}-{f.id}" data-confidence="{f.confidence}">'
            f'<td class="addr">{address_cell(f.v2)}{fh1}</td>'
            f'<td><a class="finding-name" href="#{f.topic}-{f.id}">{html.escape(f.name)}</a> '
            f"{inline_markdown(f.what)}"
            + (f'<p class="how">{"<br>".join(details)}</p>' if details else "")
            + f'</td><td class="confidence">{confidence}</td></tr>'
        )
    return table_html(["TU v2 Address", "Finding", "Confidence"], rows)


def findings_for(
    topics: dict[str, list[Finding]], topic: str, group: str | None, page: Page
) -> str:
    if topic not in topics:
        raise SystemExit(f"{page.source.name}: no docs/findings/{topic}.toml")
    records = [f for f in topics[topic] if group is None or f.group == group]
    if not records:
        raise SystemExit(f"{page.source.name}: no findings in {topic}/{group}")
    for f in records:
        if f.page and f.page != page.slug:
            raise SystemExit(f"{topic}/{f.id} is shown on both {f.page} and {page.slug}")
        f.page = page.slug
    return findings_html(records)


def hook_comments() -> dict[str, str]:
    """The comment above each [[midasm_hook]] in config/analysis/default.toml."""
    notes: dict[str, str] = {}
    pending: list[str] = []
    current = ""
    analysis = ROOT / "config/analysis/default.toml"
    if not analysis.exists():
        return notes
    for line in analysis.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line.startswith("#"):
            pending.append(line.lstrip("# "))
        elif line == "[[midasm_hook]]":
            current, pending = " ".join(pending), []
        elif line.startswith("name = "):
            name = line.split("=", 1)[1].strip().strip('"')
            notes[f"hook.{name}"] = current
        elif line:
            pending = []
    return notes


def symbol_table() -> tuple[list[dict], list[dict]]:
    """FH2 TU2 mod symbols, hooks and offsets from src/mod/fh2_symbols.inc."""

    def entries(path: str, kind: str) -> dict[str, int]:
        pattern = re.compile(rf'LAVENDER_{kind}\("([^"]+)", (0x[0-9A-Fa-f]+|\d+)\)')
        return {
            m.group(1): int(m.group(2), 0)
            for m in pattern.finditer((ROOT / path).read_text(encoding="utf-8"))
        }

    comments = hook_comments()
    sym_toml = ROOT / "config/fh2-symbols.toml"
    if sym_toml.exists():
        for line in sym_toml.read_text(encoding="utf-8").splitlines():
            match = re.match(r'"([^"]+)"\s*=\s*\S+\s*#\s*(.+)', line)
            if match:
                comments[match.group(1)] = match.group(2).strip()
    inc_path = "src/mod/fh2_symbols.inc"
    symbols = [
        {
            "name": name,
            "v2": addr,
            "kind": "hook" if name.startswith("hook.") else "symbol",
            "description": comments.get(name, ""),
        }
        for name, addr in entries(inc_path, "SYMBOL").items()
    ]
    offsets = [
        {"name": name, "v2": off, "description": comments.get(name, "")}
        for name, off in sorted(entries(inc_path, "OFFSET").items())
    ]
    return sorted(symbols, key=lambda s: (s["v2"], s["name"])), offsets


def hex_cell(value: int | None) -> str:
    return f'<td class="addr"><code>{value:08X}</code></td>' if value is not None else "<td>—</td>"


def table_html(headers: list[str], rows: list[str], cls: str = "findings") -> str:
    head = "".join(f"<th>{h}</th>" for h in headers)
    return f'<table class="{cls}"><thead><tr>{head}</tr></thead><tbody>{"".join(rows)}</tbody></table>'


def address_index(topics: dict[str, list[Finding]], prefix: str) -> tuple[dict[str, str], dict]:
    """The address index tables, and the same data for symbols.json."""
    rows: list[dict] = []
    for records in topics.values():
        for f in records:
            if not f.page:
                raise SystemExit(
                    f"finding {f.topic}/{f.id} (group {f.group!r}) is not shown on any page"
                )
            for match in GUEST_ADDRESS.finditer(f.v2):
                rows.append(
                    {
                        "address": int(match.group(1), 16),
                        "name": f.name,
                        "kind": f.topic,
                        "fh1_v4": f.fh1_v4,
                        "confidence": f.confidence,
                        "page": f"{f.page}/#{f.topic}-{f.id}",
                    }
                )
    symbols, offsets = symbol_table()
    anchors = {"symbol": "mod-symbols", "hook": "hook-sites"}
    for s in symbols:
        rows.append(
            {
                "address": s["v2"],
                "name": s["name"],
                "kind": "mod symbol" if s["kind"] == "symbol" else "hook",
                "fh1_v4": "",
                "confidence": "confirmed",
                "page": f"game-addresses/#{anchors[s['kind']]}",
            }
        )
    rows.sort(key=lambda r: (r["address"], r["kind"], r["name"]))

    index = [
        f'<tr data-confidence="{r["confidence"]}">{hex_cell(r["address"])}'
        f'<td><a href="{prefix}{r["page"]}">{html.escape(r["name"])}</a></td>'
        f'<td>{html.escape(r["kind"])}</td><td class="addr">{html.escape(r["fh1_v4"]) or "—"}</td></tr>'
        for r in rows
    ]

    def symbol_rows(kind: str) -> list[str]:
        return [
            f'<tr><td><code>{html.escape(s["name"].removeprefix("hook."))}</code></td>'
            f'{hex_cell(s["v2"])}<td>{html.escape(s["description"])}</td></tr>'
            for s in symbols
            if s["kind"] == kind
        ]

    offset_rows = [
        f'<tr><td><code>{html.escape(o["name"])}</code></td><td align="right">{o["v2"]}</td>'
        f'<td>{html.escape(o["description"])}</td></tr>'
        for o in offsets
    ]
    named = ["Name", "TU v2", "What it is"]
    parts = {
        "all": table_html(["TU v2", "Name", "Kind", "FH1 v4"], index, "findings address-index"),
        "symbols": table_html(named, symbol_rows("symbol")),
        "hooks": table_html(named, symbol_rows("hook")),
        "offsets": table_html(["Name", '<span class="num">TU v2</span>', "What it is"], offset_rows),
    }
    export = {
        "executables": {"v2": "default.xex+tu2 (0.0.2.12, A9DEA6F1D1200AF8)"},
        "addresses": [r | {"address": f"0x{r['address']:08X}"} for r in rows],
        "offsets": offsets,
    }
    return parts, export


def render_markdown(text: str) -> tuple[str, list[dict]]:
    converter = markdown.Markdown(
        extensions=["tables", "fenced_code", "codehilite", "toc", "attr_list", "md_in_html"],
        extension_configs={
            "codehilite": {"guess_lang": False, "css_class": "code"},
            "toc": {
                "toc_depth": "2-3",
                "slugify": slugify,
                "permalink": "#",
                "permalink_class": "anchor",
                "permalink_title": "Link to this section",
            },
        },
    )
    body = converter.convert(text)
    return body, converter.toc_tokens


def diagram_html(name: str, caption: str) -> str:
    """An inline SVG diagram, themed by the site's colours through CSS classes."""
    path = SITE / "diagrams" / f"{name}.svg"
    if not path.is_file():
        raise SystemExit(f"missing diagram {path.relative_to(ROOT)}")
    svg = path.read_text(encoding="utf-8").strip()
    svg = svg.replace('id="arrow"', f'id="arrow-{name}"').replace(
        "url(#arrow)", f"url(#arrow-{name})"
    )
    return f'<figure class="diagram">{svg}<figcaption>{caption}</figcaption></figure>'


def flatten_toc(tokens: list[dict]) -> list[dict]:
    items = []
    for token in tokens:
        if token["level"] == 1:
            items += flatten_toc(token["children"])
            continue
        items.append(token)
        items += [child for child in token["children"] if child["level"] == 3]
    return items


def rewrite_links(body: str, page: Page, slugs: set[str]) -> str:
    prefix = "../" * page.depth

    def replace(match: re.Match) -> str:
        target, anchor = match.group(1), match.group(2) or ""
        name = Path(target).name
        stem = "" if name == "index" else name
        if "/" in target or (stem and stem not in slugs):
            raise SystemExit(
                f"{page.source.name}: link to {target}.md is not a site page; "
                f"use a full {REPO_URL} URL"
            )
        return (
            f'href="{prefix}{stem + "/" if stem else ""}{anchor}"'
            if stem or anchor
            else f'href="{prefix or "./"}"'
        )

    return MD_LINK.sub(replace, body)


def page_href(prefix: str, page: Page) -> str:
    return prefix + (page.slug + "/" if page.slug else "") or "./"


def nav_html(pages: list[Page], current: Page | None, prefix: str) -> str:
    parts = []
    for section in SECTIONS:
        entries = [p for p in pages if p.section == section]
        if not entries and section != "Project":
            continue
        parts.append(f'<p class="nav-section">{section}</p><ul>')
        for page in entries:
            attrs = ' aria-current="page"' if page is current else ""
            parts.append(
                f'<li><a href="{page_href(prefix, page)}"{attrs}>{html.escape(page.title)}</a></li>'
            )
        if section == "Project":
            parts.append(
                f'<li><a href="{REPO_URL}/blob/{BRANCH}/docs/LEGAL.md">Legal '
                f'<span class="ext" aria-hidden="true">↗</span></a></li>'
            )
            parts.append(
                f'<li><a href="{REPO_URL}/blob/{BRANCH}/CHANGELOG.md">Changelog '
                f'<span class="ext" aria-hidden="true">↗</span></a></li>'
            )
        parts.append("</ul>")
    return "\n".join(parts)


def toc_html(items: list[dict]) -> str:
    if len(items) < 2:
        return ""
    links = "".join(
        f'<li class="toc-l{item["level"]}"><a href="#{item["id"]}">{item["name"]}</a></li>'
        for item in items
    )
    return f'<nav class="toc" aria-label="On this page"><p>On this page</p><ul>{links}</ul></nav>'


def pager_html(pages: list[Page], current: Page) -> str:
    index = pages.index(current)
    prefix = "../" * current.depth
    cells = []
    for offset, label, cls in ((-1, "Previous", "prev"), (1, "Next", "next")):
        position = index + offset
        if 0 <= position < len(pages):
            page = pages[position]
            cells.append(
                f'<a class="pager-{cls}" href="{page_href(prefix, page)}"><span>{label}</span>'
                f"{html.escape(page.title)}</a>"
            )
        else:
            cells.append("<span></span>")
    return f'<nav class="pager" aria-label="Pages">{"".join(cells)}</nav>'


class LinkAndIdCollector(HTMLParser):
    def __init__(self) -> None:
        super().__init__()
        self.ids: set[str] = set()
        self.hrefs: list[str] = []
        self.srcs: list[str] = []

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        for name, value in attrs:
            if not value:
                continue
            if name == "id":
                self.ids.add(value)
            elif name == "href" and tag in ("a", "link"):
                self.hrefs.append(value)
            elif name == "src" and tag in ("img", "script"):
                self.srcs.append(value)


def validate_output(out: Path, base_prefix: str) -> tuple[int, int]:
    """Verify every internal link, asset src, and #anchor resolves inside `out`."""
    html_files = sorted(out.rglob("*.html"))
    ids_by_file: dict[Path, set[str]] = {}
    parsed: dict[Path, LinkAndIdCollector] = {}
    for file in html_files:
        collector = LinkAndIdCollector()
        collector.feed(file.read_text(encoding="utf-8"))
        ids_by_file[file.resolve()] = collector.ids
        parsed[file] = collector

    errors: list[str] = []
    checked_links = 0
    checked_anchors = 0

    for file, collector in parsed.items():
        rel_dir = file.parent.relative_to(out).as_posix()
        rel_dir = "" if rel_dir == "." else rel_dir

        for ref in collector.hrefs + collector.srcs:
            if ref.startswith(("http://", "https://", "mailto:", "javascript:")):
                continue
            split = urllib.parse.urlsplit(ref)
            path_part = urllib.parse.unquote(split.path)
            fragment = urllib.parse.unquote(split.fragment)

            if not path_part:
                target = file.resolve()
            elif path_part.startswith("/"):
                trimmed = path_part
                if trimmed.startswith(base_prefix):
                    trimmed = trimmed[len(base_prefix) :]
                else:
                    trimmed = trimmed.lstrip("/")
                target = (out / trimmed).resolve()
            else:
                joined = posixpath.normpath(posixpath.join(rel_dir, path_part))
                if joined == ".":
                    joined = ""
                if joined.startswith(".."):
                    errors.append(f"{file.relative_to(out)}: link escapes output root: {ref!r}")
                    continue
                target = (out / joined).resolve()

            if target.is_dir():
                target = (target / "index.html").resolve()

            if not target.is_file():
                errors.append(f"{file.relative_to(out)}: broken link {ref!r} -> {target}")
                continue
            checked_links += 1

            if fragment:
                checked_anchors += 1
                target_ids = ids_by_file.get(target)
                if target_ids is None or fragment not in target_ids:
                    errors.append(
                        f"{file.relative_to(out)}: missing anchor #{fragment} in "
                        f"{target.relative_to(out)} (from {ref!r})"
                    )

    if errors:
        raise SystemExit("Link/anchor validation failed:\n  " + "\n  ".join(errors))
    return checked_links, checked_anchors


def build(out: Path, offline: bool = False) -> None:
    pages = sorted(
        (read_page(p) for p in (SITE / "pages").glob("*.md")),
        key=lambda p: (SECTIONS.index(p.section), p.order, p.title),
    )
    slugs = {p.slug for p in pages if p.slug}
    template = (SITE / "template.html").read_text(encoding="utf-8")
    release = latest_release(offline=offline)
    topics = load_findings()

    if out.exists():
        shutil.rmtree(out)
    (out / "img").mkdir(parents=True)
    for name in ("style.css", "site.js"):
        shutil.copyfile(SITE / "static" / name, out / name)
    for name, source in STATIC_FROM_REPO.items():
        src_path = ROOT / source
        if not src_path.is_file():
            raise SystemExit(f"missing static asset {source}")
        shutil.copyfile(src_path, out / name)

    rendered_pages: list[tuple[Page, str, list[dict]]] = []
    for page in pages:
        text = page.body.replace("{{release}}", release_block(release))
        if "{{features}}" in text:
            text = text.replace("{{features}}", features_markdown())
        body, toc = render_markdown(text)
        body = FINDINGS.sub(lambda m: findings_for(topics, m.group(1), m.group(2), page), body)
        rendered_pages.append((page, body, toc))

    # Ensure every finding in docs/findings/*.toml is rendered on a page even if
    # no page embeds {{addresses:...}}.
    for records in topics.values():
        for f in records:
            if not f.page:
                raise SystemExit(
                    f"finding {f.topic}/{f.id} (group {f.group!r}) is not shown on any page"
                )

    for page, body, toc in rendered_pages:
        if ADDRESSES.search(body):
            parts, export = address_index(topics, "../" * page.depth)
            body = ADDRESSES.sub(lambda m: parts[m.group(1)], body)
            (out / "symbols.json").write_text(json.dumps(export, indent=1), encoding="utf-8")
        body = rewrite_links(body, page, slugs)
        body = DIAGRAM.sub(lambda m: diagram_html(m.group(1), m.group(2)), body)
        if "{{diagram:" in body:
            raise SystemExit(
                f"{page.source.name}: a diagram placeholder must be a paragraph of its own"
            )
        body = re.sub(r"<table\b", '<div class="table-wrap"><table', body).replace(
            "</table>", "</table></div>"
        )
        prefix = "../" * page.depth
        body = body.replace('src="img/', f'src="{prefix}img/')
        version = release["tag"] if release else ""
        source = page.source.relative_to(ROOT).as_posix()
        values = {
            "title": "Lavender Shift" if not page.slug else f"{page.title} · Lavender Shift",
            "description": html.escape(page.description, quote=True),
            "root": prefix or "./",
            "nav": nav_html(pages, page, prefix),
            "toc": toc_html(flatten_toc(toc)),
            "content": body,
            "pager": pager_html(pages, page),
            "repo": REPO_URL,
            "version": html.escape(version),
            "edit": f'<a href="{REPO_URL}/edit/{BRANCH}/{source}">Edit this page on GitHub</a>',
            "page_class": "home" if not page.slug else "doc",
            "channel": channel_note(release),
        }
        rendered = re.sub(r"\{\{(\w+)\}\}", lambda m: values[m.group(1)], template)
        target = out / page.output
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(rendered, encoding="utf-8")

    (out / ".nojekyll").write_text("", encoding="utf-8")
    base = os.environ.get("SITE_BASE", "/lavender-shift/")
    missing = {
        "title": "Not found · Lavender Shift",
        "description": "",
        "root": base,
        "nav": nav_html(pages, None, base),
        "toc": "",
        "pager": "",
        "repo": REPO_URL,
        "content": (
            f"<h1>Page not found</h1><p>Nothing lives at this address. "
            f'Start from the <a href="{base}">overview</a>.</p>'
        ),
        "version": html.escape(release["tag"] if release else ""),
        "edit": "",
        "page_class": "doc",
        "channel": "",
    }
    (out / "404.html").write_text(
        re.sub(r"\{\{(\w+)\}\}", lambda m: missing[m.group(1)], template), encoding="utf-8"
    )

    links, anchors = validate_output(out, base)
    print(
        f"built {len(pages)} pages into {out} "
        f"(verified {links} internal links and {anchors} anchors, 0 errors)"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, default=SITE / "_build")
    parser.add_argument("--offline", action="store_true", help="Skip querying GitHub Releases API")
    args = parser.parse_args()
    build(args.out.resolve(), offline=args.offline)


if __name__ == "__main__":
    main()
