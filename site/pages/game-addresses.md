---
title: Address index
section: Reverse engineering
order: 4
description: Every FH2 TU2 guest address named in docs/findings, plus the complete mod symbol table, mid-assembly hook sites, and structure offsets.
---

# Address index

Every *Forza Horizon 2* TU2 (`0.0.2.12`, SHA-256 prefix `A9DEA6F1D1200AF8`) guest address recorded in `docs/findings/*.toml`, `src/mod/fh2_symbols.inc`, and `config/analysis/default.toml`, sorted by address. The same data is exported to [`symbols.json`](https://arcanite24.github.io/lavender-shift/symbols.json) during the site build.

## All addresses

{{addresses:all}}

## Mod symbols

Semantic symbols exposed to native mods through `find_symbol` (`include/lavender_mod.h`), sourced from `config/fh2-symbols.toml` and `src/mod/fh2_symbols.inc`.

{{addresses:symbols}}

## Hook sites

Mid-assembly hooks registered in `config/analysis/default.toml`, also queryable by mods as `hook.<name>`.

{{addresses:hooks}}

## Structure offsets

Verified byte offsets inside FH2 TU2 structures, exposed to native mods through `find_offset`.

{{addresses:offsets}}
