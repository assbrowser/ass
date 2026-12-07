#!/usr/bin/env python3
"""Offline EasyList / EasyPrivacy compiler for Ass Shield (`crates/ass-perf`).

Parses `crates/ass-perf/data/easylist_core.txt` into sorted zero-alloc static
tables in `crates/ass-perf/src/easylist_compiled.rs`. Runs offline at build/prep
time so Chromium starts with zero network calls and evaluates requests in O(log N).
"""

from __future__ import annotations

import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC_RULES = ROOT / "crates" / "ass-perf" / "data" / "easylist_core.txt"
OUT_RS = ROOT / "crates" / "ass-perf" / "src" / "easylist_compiled.rs"

# Bitflags encoded in `u16`:
#   bit 0 (0x0001): STRICT tier (otherwise STANDARD)
#   bit 1 (0x0002): RESOURCE_SCRIPT
#   bit 2 (0x0004): RESOURCE_IMAGE
#   bit 3 (0x0008): RESOURCE_XHR
#   bit 4 (0x0010): RESOURCE_SUBFRAME
#   bit 5 (0x0020): RESOURCE_PING
# Note: when bits 1..5 are all 0, the rule matches all non-mainframe subresources.
FLAG_STRICT = 1 << 0
FLAG_SCRIPT = 1 << 1
FLAG_IMAGE = 1 << 2
FLAG_XHR = 1 << 3
FLAG_SUBFRAME = 1 << 4
FLAG_PING = 1 << 5


def parse_options(opts_str: str) -> int:
    flags = 0
    for tok in (t.strip().lower() for t in opts_str.split(",") if t.strip()):
        if tok == "strict":
            flags |= FLAG_STRICT
        elif tok == "script":
            flags |= FLAG_SCRIPT
        elif tok == "image":
            flags |= FLAG_IMAGE
        elif tok in ("xmlhttprequest", "xhr"):
            flags |= FLAG_XHR
        elif tok in ("subdocument", "subframe"):
            flags |= FLAG_SUBFRAME
        elif tok == "ping":
            flags |= FLAG_PING
        elif tok == "third-party":
            pass
    return flags


def compile_rules(lines: list[str]) -> tuple[dict[str, int], set[str], dict[str, int], int]:
    domain_rules: dict[str, int] = {}
    exceptions: set[str] = set()
    path_rules: dict[str, int] = {}
    parsed_count = 0

    for raw in lines:
        line = raw.strip()
        if not line or line.startswith("!") or line.startswith("["):
            continue
        opts = ""
        if "$" in line:
            line, opts = line.split("$", 1)
        flags = parse_options(opts)

        if line.startswith("@@||"):
            dom = line[4:].rstrip("^/").strip().lower()
            if dom and all(c.isalnum() or c in ".-" for c in dom):
                exceptions.add(dom)
                parsed_count += 1
        elif line.startswith("||"):
            dom = line[2:].rstrip("^/").strip().lower()
            if dom and all(c.isalnum() or c in ".-" for c in dom):
                prev = domain_rules.get(dom)
                if prev is None:
                    domain_rules[dom] = flags
                else:
                    # Merge flags safely; lower tier wins when combining.
                    strict = (prev & FLAG_STRICT) & (flags & FLAG_STRICT)
                    res_prev = prev & ~FLAG_STRICT
                    res_new = flags & ~FLAG_STRICT
                    res = 0 if (res_prev == 0 or res_new == 0) else (res_prev | res_new)
                    domain_rules[dom] = strict | res
                parsed_count += 1
        elif line.startswith("/"):
            needle = line.lower()
            if len(needle) >= 4:
                prev = path_rules.get(needle)
                path_rules[needle] = flags if prev is None else (prev & FLAG_STRICT) & (flags & FLAG_STRICT)
                parsed_count += 1

    return domain_rules, exceptions, path_rules, parsed_count


def render_rust(
    domain_rules: dict[str, int],
    exceptions: set[str],
    path_rules: dict[str, int],
    parsed_count: int,
) -> str:
    sorted_domains = sorted(domain_rules.items(), key=lambda kv: kv[0])
    sorted_exceptions = sorted(exceptions)
    sorted_paths = sorted(path_rules.items(), key=lambda kv: kv[0])

    out: list[str] = [
        "// Auto-generated from crates/ass-perf/data/easylist_core.txt by scripts/compile-easylist.py.",
        "// Do not edit manually; re-run `python3 scripts/compile-easylist.py` after updating rules.",
        "",
        "pub(crate) const FLAG_STRICT: u16 = 1 << 0;",
        "pub(crate) const FLAG_SCRIPT: u16 = 1 << 1;",
        "pub(crate) const FLAG_IMAGE: u16 = 1 << 2;",
        "pub(crate) const FLAG_XHR: u16 = 1 << 3;",
        "pub(crate) const FLAG_SUBFRAME: u16 = 1 << 4;",
        "pub(crate) const FLAG_PING: u16 = 1 << 5;",
        "pub(crate) const RESOURCE_MASK: u16 =",
        "    FLAG_SCRIPT | FLAG_IMAGE | FLAG_XHR | FLAG_SUBFRAME | FLAG_PING;",
        "",
        f"pub(crate) const COMPILED_FILTER_COUNT: usize = {parsed_count};",
        "",
        "/// Sorted EasyList + EasyPrivacy exception domains (`@@||domain^`).",
        "pub(crate) const EXCEPTION_DOMAINS: &[&str] = &[",
    ]
    for dom in sorted_exceptions:
        out.append(f'    "{dom}",')
    out.append("];")
    out.append("")
    out.append("/// Sorted EasyList + EasyPrivacy domain rules `(domain, flags)`.")
    out.append("pub(crate) const COMPILED_DOMAIN_RULES: &[(&str, u16)] = &[")
    for dom, fl in sorted_domains:
        out.append(f'    ("{dom}", {fl}),')
    out.append("];")
    out.append("")
    out.append("/// Sorted EasyList + EasyPrivacy path/query token rules `(needle, flags)`.")
    out.append("pub(crate) const COMPILED_PATH_RULES: &[(&str, u16)] = &[")
    for needle, fl in sorted_paths:
        escaped = needle.replace("\\", "\\\\").replace('"', '\\"')
        out.append(f'    ("{escaped}", {fl}),')
    out.append("];")
    out.append("")
    return "\n".join(out)


def main() -> int:
    check_only = "--check" in sys.argv[1:]
    lines = SRC_RULES.read_text(encoding="utf-8").splitlines()
    domain_rules, exceptions, path_rules, parsed_count = compile_rules(lines)
    generated = render_rust(domain_rules, exceptions, path_rules, parsed_count)
    if check_only:
        existing = OUT_RS.read_text(encoding="utf-8") if OUT_RS.exists() else ""
        if existing != generated:
            print(
                f"compile-easylist: {OUT_RS.relative_to(ROOT)} is stale; run python3 scripts/compile-easylist.py",
                file=sys.stderr,
            )
            return 1
        print(f"compile-easylist: up-to-date ({parsed_count} rules)")
        return 0
    OUT_RS.write_text(generated, encoding="utf-8")
    print(
        f"compile-easylist: wrote {OUT_RS.relative_to(ROOT)} "
        f"({len(domain_rules)} domains, {len(exceptions)} exceptions, {len(path_rules)} paths, {parsed_count} rules)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
