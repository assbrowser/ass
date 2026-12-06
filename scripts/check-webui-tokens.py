#!/usr/bin/env python3
"""Static checks for ass unified WebUI package (`webui/`).

Verifies:
1. `webui/tokens.css` matches `design/tokens.css` byte-for-byte.
2. Zero hard-coded hex/rgb/hsl/named colors exist in `webui/settings/settings.css`
   (and `start.css` / `theme.css`) — all colors derive from CSS variables.
3. All HTML pages under `webui/` enforce strict CSP / XSS hygiene: no inline `<style>`,
   `style="..."`, inline `<script>`, `on*` event handlers, `javascript:`/`vbscript:`/
   `data:text/html` URIs, remote `<script src>`, or unexpected `<script>` attributes.
4. All SVG assets under `webui/` (`webui/**/*.svg`) contain no `<script>`, `<foreignObject>`,
   `on*` event handlers, or `javascript:`/`vbscript:`/`data:text/html` URIs.
5. All JS files under `webui/` pass syntax checks (`node --check` if available, else
   Python structural sanity check).
"""

from __future__ import annotations

from html.parser import HTMLParser
import pathlib
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parent.parent
DESIGN_TOKENS = ROOT / "design" / "tokens.css"
WEBUI_DIR = ROOT / "webui"
WEBUI_TOKENS = WEBUI_DIR / "tokens.css"
SETTINGS_CSS = WEBUI_DIR / "settings" / "settings.css"

CSS_COMMENT_RE = re.compile(r"/\*.*?\*/", re.DOTALL)
HEX_COLOR_RE = re.compile(r"#[0-9a-fA-F]{3,8}\b")
FUNC_COLOR_RE = re.compile(
    r"\b(?:rgb|rgba|hsl|hsla|hwb|lab|lch|oklab|oklch)\s*\(", re.IGNORECASE
)
NAMED_COLOR_RE = re.compile(
    r"(?:color|background(?:-color)?|border(?:-(?:top|right|bottom|left))?-color|"
    r"outline-color|fill|stroke|caret-color)\s*:\s*[^;]*\b"
    r"(?:white|black|red|green|blue|yellow|orange|purple|pink|gray|grey|silver|navy|teal|maroon|olive|lime|aqua|fuchsia)\b",
    re.IGNORECASE,
)


def check_tokens_parity() -> list[str]:
    errors: list[str] = []
    if not DESIGN_TOKENS.is_file():
        return [f"Missing canonical tokens file: {DESIGN_TOKENS}"]
    if not WEBUI_TOKENS.is_file():
        return [f"Missing WebUI tokens file: {WEBUI_TOKENS}"]
    canonical = DESIGN_TOKENS.read_bytes()
    webui = WEBUI_TOKENS.read_bytes()
    if canonical != webui:
        errors.append(
            f"{WEBUI_TOKENS} does not match {DESIGN_TOKENS} byte-for-byte "
            f"({len(webui)} vs {len(canonical)} bytes)"
        )
    return errors


def check_css_no_hardcoded_colors(css_path: pathlib.Path) -> list[str]:
    errors: list[str] = []
    if not css_path.is_file():
        return [f"Missing stylesheet: {css_path}"]
    raw = css_path.read_text(encoding="utf-8")
    stripped = CSS_COMMENT_RE.sub("", raw)

    for idx, line in enumerate(stripped.splitlines(), start=1):
        if m := HEX_COLOR_RE.search(line):
            errors.append(f"{css_path}:{idx}: hard-coded hex color `{m.group(0)}`")
        if m := FUNC_COLOR_RE.search(line):
            errors.append(f"{css_path}:{idx}: hard-coded color function `{m.group(0)}`")
        if m := NAMED_COLOR_RE.search(line):
            errors.append(f"{css_path}:{idx}: hard-coded named color in `{m.group(0)}`")

    if "var(--" not in stripped:
        errors.append(f"{css_path}: expected CSS variable references (var(--...))")
    return errors


EVENT_HANDLER_ATTR_RE = re.compile(r"^on[a-z]+$", re.IGNORECASE)
INLINE_EVENT_HANDLER_RAW_RE = re.compile(r"""(?:\s|/)(on[a-z]+)\s*=""", re.IGNORECASE)
DANGEROUS_URI_RE = re.compile(
    r"^(?:javascript:|vbscript:|data:text/html)", re.IGNORECASE
)
RAW_DANGEROUS_URI_RE = re.compile(
    r"""(?:javascript\s*:|vbscript\s*:|data\s*:\s*text/html)""", re.IGNORECASE
)
REMOTE_OR_SCHEME_SRC_RE = re.compile(
    r"^(?:https?:|//|\\\\|[a-z][a-z0-9+.-]*:)", re.IGNORECASE
)
ALLOWED_SCRIPT_ATTRS = frozenset({"src", "type", "defer"})
ALLOWED_SCRIPT_TYPES = frozenset({"module", "text/javascript"})


def _normalize_uri(value: str) -> str:
    return re.sub(r"[\x00-\x20]+", "", value).lower()


class _WebUiHtmlAuditor(HTMLParser):
    def __init__(self, html_path: pathlib.Path) -> None:
        super().__init__(convert_charrefs=True)
        self.html_path = html_path
        self.errors: list[str] = []
        self._in_script = False
        self._script_body_parts: list[str] = []

    def _err(self, msg: str) -> None:
        line, _ = self.getpos()
        self.errors.append(f"{self.html_path}:{line}: {msg}")

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        t = tag.lower()
        if t == "style":
            self._err("inline <style> violates strict CSP")
        if t == "foreignobject":
            self._err("<foreignObject> is forbidden in WebUI HTML/SVG")

        attr_map: dict[str, str] = {}
        for raw_name, raw_val in attrs:
            name = raw_name.lower()
            val = "" if raw_val is None else raw_val
            if name == "style":
                self._err("inline style= attribute violates Trusted Types / CSP")
            if name == "srcdoc":
                self._err("srcdoc= attribute violates strict CSP")
            if EVENT_HANDLER_ATTR_RE.fullmatch(name):
                self._err(f"inline event handler `{name}=` violates strict CSP")
            norm_val = _normalize_uri(val)
            if DANGEROUS_URI_RE.match(norm_val):
                self._err(f"dangerous URI in `{name}` attribute: `{val}`")
            attr_map[name] = val

        if t == "script":
            self._in_script = True
            self._script_body_parts = []
            unexpected = sorted(k for k in attr_map if k not in ALLOWED_SCRIPT_ATTRS)
            if unexpected:
                self._err(
                    f"unexpected attribute(s) on <script>: {', '.join(unexpected)}"
                )
            if "type" in attr_map and attr_map["type"].strip().lower() not in ALLOWED_SCRIPT_TYPES:
                self._err(f"disallowed <script type={attr_map['type']!r}>")
            src = attr_map.get("src", "").strip()
            if not src:
                self._err("inline or src-less <script> violates strict CSP")
            else:
                norm_src = _normalize_uri(src)
                if REMOTE_OR_SCHEME_SRC_RE.match(norm_src) or "://" in norm_src:
                    self._err(f"remote or non-relative <script src={src!r}> is forbidden")

    def handle_startendtag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        self.handle_starttag(tag, attrs)
        if tag.lower() == "script":
            self._in_script = False
            self._script_body_parts = []

    def handle_data(self, data: str) -> None:
        if self._in_script:
            self._script_body_parts.append(data)

    def handle_endtag(self, tag: str) -> None:
        if tag.lower() == "script" and self._in_script:
            body = "".join(self._script_body_parts).strip()
            if body:
                self._err("inline <script> body violates strict CSP")
            self._in_script = False
            self._script_body_parts = []


def check_html_csp_hygiene(html_path: pathlib.Path) -> list[str]:
    text = html_path.read_text(encoding="utf-8")
    auditor = _WebUiHtmlAuditor(html_path)
    auditor.feed(text)
    auditor.close()
    errors = list(auditor.errors)
    if auditor._in_script:
        errors.append(f"{html_path}: unclosed <script> tag")
    # Defense-in-depth raw scan for malformed tags / attribute smuggling.
    if re.search(r"<style\b", text, re.IGNORECASE) and not any("<style>" in e for e in errors):
        errors.append(f"{html_path}: inline <style> violates strict CSP")
    if re.search(r"\sstyle\s*=", text, re.IGNORECASE) and not any("style=" in e for e in errors):
        errors.append(f"{html_path}: inline style= attribute violates Trusted Types / CSP")
    for m in INLINE_EVENT_HANDLER_RAW_RE.finditer(text):
        attr = m.group(1).lower()
        if not any(f"`{attr}=`" in e for e in errors):
            errors.append(f"{html_path}: inline event handler `{attr}=` violates strict CSP")
    return errors


def check_svg_hygiene(svg_path: pathlib.Path) -> list[str]:
    errors: list[str] = []
    text = svg_path.read_text(encoding="utf-8")
    try:
        root = ET.fromstring(text)
    except ET.ParseError as exc:
        errors.append(f"{svg_path}: invalid SVG XML: {exc}")
        root = None

    if root is not None:
        for elem in root.iter():
            local_tag = elem.tag.rsplit("}", 1)[-1].lower()
            if local_tag in {"script", "foreignobject", "iframe", "object", "embed"}:
                errors.append(f"{svg_path}: forbidden SVG element <{local_tag}>")
            for raw_attr, raw_val in elem.attrib.items():
                local_attr = raw_attr.rsplit("}", 1)[-1].lower()
                if EVENT_HANDLER_ATTR_RE.fullmatch(local_attr):
                    errors.append(f"{svg_path}: forbidden SVG event handler `{local_attr}=`")
                norm_val = _normalize_uri(raw_val)
                if DANGEROUS_URI_RE.match(norm_val):
                    errors.append(
                        f"{svg_path}: forbidden URI in SVG `{local_attr}` attribute: `{raw_val}`"
                    )

    # Raw text defense-in-depth (catches comments/CDATA/malformed tag smuggling).
    if re.search(r"<\s*script\b", text, re.IGNORECASE) and not any("<script>" in e for e in errors):
        errors.append(f"{svg_path}: forbidden `<script` in SVG")
    if re.search(r"<\s*foreignobject\b", text, re.IGNORECASE) and not any(
        "<foreignobject>" in e for e in errors
    ):
        errors.append(f"{svg_path}: forbidden `<foreignObject` in SVG")
    if INLINE_EVENT_HANDLER_RAW_RE.search(text) and not any("event handler" in e for e in errors):
        errors.append(f"{svg_path}: forbidden `on*=` event handler in SVG")
    if RAW_DANGEROUS_URI_RE.search(text) and not any("forbidden URI" in e for e in errors):
        errors.append(f"{svg_path}: forbidden `javascript:`/`vbscript:`/`data:text/html` URI in SVG")
    return errors


_REGEX_PRECEDING_KEYWORDS = frozenset(
    {
        "return",
        "case",
        "throw",
        "in",
        "of",
        "typeof",
        "void",
        "delete",
        "new",
        "else",
        "do",
        "yield",
        "await",
    }
)
_REGEX_PRECEDING_PUNCT = frozenset("([,{;:!=?&|^~+*%<>-")


def _can_start_regex(prev_token: str) -> bool:
    if not prev_token:
        return True
    if prev_token in _REGEX_PRECEDING_KEYWORDS:
        return True
    return len(prev_token) == 1 and prev_token in _REGEX_PRECEDING_PUNCT


def python_js_sanity(js_path: pathlib.Path) -> list[str]:
    src = js_path.read_text(encoding="utf-8")
    if not src.strip():
        return [f"{js_path}: JS file is empty"]
    pairs = {"(": ")", "[": "]", "{": "}"}
    closing = {v: k for k, v in pairs.items()}
    stack: list[str] = []
    in_quote: str | None = None
    in_line_comment = False
    in_block_comment = False
    in_regex = False
    in_regex_class = False
    escaped = False
    prev_token = ""
    i = 0
    n = len(src)
    while i < n:
        ch = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
            i += 1
            continue
        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 2
                continue
            i += 1
            continue
        if in_quote is not None:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == in_quote:
                in_quote = None
                prev_token = "STR"
            i += 1
            continue
        if in_regex:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == "[":
                in_regex_class = True
            elif ch == "]" and in_regex_class:
                in_regex_class = False
            elif ch == "/" and not in_regex_class:
                in_regex = False
                prev_token = "REGEX"
            elif ch == "\n":
                return [f"{js_path}: unterminated regex literal"]
            i += 1
            continue
        if ch == "/" and nxt == "/":
            in_line_comment = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block_comment = True
            i += 2
            continue
        if ch == "/" and _can_start_regex(prev_token):
            in_regex = True
            in_regex_class = False
            escaped = False
            i += 1
            continue
        if ch in ("'", '"', "`"):
            in_quote = ch
            escaped = False
            i += 1
            continue
        if ch in pairs:
            stack.append(ch)
            prev_token = ch
        elif ch in closing:
            if not stack or stack[-1] != closing[ch]:
                return [f"{js_path}: unbalanced `{ch}`"]
            stack.pop()
            prev_token = ch
        elif ch.isalpha() or ch in ("_", "$"):
            j = i + 1
            while j < n and (src[j].isalnum() or src[j] in ("_", "$")):
                j += 1
            prev_token = src[i:j]
            i = j
            continue
        elif not ch.isspace():
            prev_token = ch
        i += 1
    if in_block_comment:
        return [f"{js_path}: unclosed block comment"]
    if in_quote is not None:
        return [f"{js_path}: unclosed string literal `{in_quote}`"]
    if in_regex:
        return [f"{js_path}: unterminated regex literal"]
    if stack:
        return [f"{js_path}: unclosed delimiter `{stack[-1]}`"]
    return []


def check_js_syntax(js_files: list[pathlib.Path]) -> tuple[list[str], str]:
    errors: list[str] = []
    node = shutil.which("node")
    if node:
        for js_path in js_files:
            proc = subprocess.run(
                [node, "--check", str(js_path)],
                capture_output=True,
                text=True,
                check=False,
            )
            if proc.returncode != 0:
                msg = (proc.stderr or proc.stdout).strip()
                errors.append(f"{js_path}: node --check failed: {msg}")
        return errors, f"node --check ({node})"

    for js_path in js_files:
        errors.extend(python_js_sanity(js_path))
    return errors, "python sanity check"


def main() -> int:
    errors: list[str] = []
    errors.extend(check_tokens_parity())

    css_files = sorted(WEBUI_DIR.rglob("*.css"))
    css_targets = [p for p in css_files if p != WEBUI_TOKENS]
    if SETTINGS_CSS not in css_targets:
        errors.append(f"Missing required stylesheet: {SETTINGS_CSS}")
    for css_path in css_targets:
        errors.extend(check_css_no_hardcoded_colors(css_path))

    html_files = sorted(WEBUI_DIR.rglob("*.html"))
    for html_path in html_files:
        errors.extend(check_html_csp_hygiene(html_path))

    svg_files = sorted(WEBUI_DIR.rglob("*.svg"))
    for svg_path in svg_files:
        errors.extend(check_svg_hygiene(svg_path))

    js_files = sorted(WEBUI_DIR.rglob("*.js"))
    if not js_files:
        errors.append("No JS files found under webui/")
    js_errors, js_checker = check_js_syntax(js_files)
    errors.extend(js_errors)

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(
        f"check-webui-tokens.py: OK — tokens parity verified, "
        f"{len(css_targets)} stylesheets have zero hard-coded colors, "
        f"{len(html_files)} HTML files CSP-clean, "
        f"{len(svg_files)} SVG files clean, "
        f"{len(js_files)} JS files passed {js_checker}."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
