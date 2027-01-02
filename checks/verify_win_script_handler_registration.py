#!/usr/bin/env python3
"""Windows JS-bridge registration order check (Tinman).

Bug (first-run setup wizard dead on Windows): on Windows the "wx" script message
handler is registered SYNCHRONOUSLY inside WebView::CreateWebView. The registration
lambda's guard looks the view up via webview_ref(), which resolves only views
already listed in g_webviews -- so a view that is live but not yet *published*
(SetRefData + g_webviews.push_back) reads as dead and registration is skipped,
leaving every Windows webview without a JS->C++ bridge (postMessage traffic dead;
the wizard hangs on its handshake and the region page's Next button throws before
navigating). Regression introduced by commit fafda34c9, which made the guard
require liveness without moving the publish earlier. Upstream avoided it by
proceeding on a null ref (if (ref && ...)).

Invariant:
- Publish means the statement PAIR SetRefData(new WebViewRef(webView)); followed by
  g_webviews.push_back(webView); -- both as real code, not comments.
- In WebView::CreateWebView each statement appears exactly twice (success branch +
  FakeWebView fallback): no double publish, no zero publish.
- The success pair executes BEFORE the synchronous addScriptMessageHandler(webView)
  call -- i.e. neither the pair nor the call may sit inside a #ifndef __WIN32__
  region, and the pair must precede the last code occurrence of the call.
- That synchronous call site must exist outside #ifndef __WIN32__ at all.

Run from anywhere: python3 checks/verify_win_script_handler_registration.py
[<WebView.cpp>]
"""
import re
import sys
from pathlib import Path

DEFAULT_PATH = Path(__file__).resolve().parents[1] / "src/slic3r/GUI/Widgets/WebView.cpp"

SETREF = re.compile(r"^webView->SetRefData\(new WebViewRef\(webView\)\);$")
PUSH = re.compile(r"^g_webviews\.push_back\(webView\);$")


def strip_comments(text: str) -> str:
    """Blank out // line comments, keeping line structure (offsets as line numbers)."""
    return re.sub(r"//[^\n]*", "", text)


def win_disabled_mask(lines):
    """True for lines compiled OUT on Windows: inside #ifndef __WIN32__ (no #else
    branch taken by MSVC) or inside #ifdef/#if !__WIN32__ style blocks. Tracks
    nesting; conservative for the two shapes that occur in this file."""
    mask = [False] * len(lines)
    stack = []  # each entry: bool "currently disabled on Windows"
    cond_re = re.compile(r"^\s*#\s*(ifdef|ifndef|if|else|elif|endif)\b(.*)$")
    for i, line in enumerate(lines):
        for entry in stack:
            mask[i] = entry["off"]
        m = cond_re.match(line)
        if not m:
            continue
        kind, rest = m.group(1), m.group(2).strip()
        if kind == "ifdef":
            off = re.match(r"^(__WXMAC__|__linux__)$", rest) is not None
            stack.append({"off": off})
        elif kind == "ifndef":
            off = re.match(r"^__WIN32__$", rest) is not None
            stack.append({"off": off})
        elif kind == "if":
            off = re.search(r"!defined\(__WIN32__\)|!__WIN32__", rest) is not None
            stack.append({"off": off})
        elif kind == "else":
            if stack:
                stack[-1]["off"] = not stack[-1]["off"]
        elif kind == "elif":
            if stack:
                stack[-1]["off"] = True  # elif branches: treat as disabled; none present today
        elif kind == "endif":
            if stack:
                stack.pop()
        for entry in stack:
            mask[i] = mask[i] or entry["off"]
    return mask


def createwebview_scope(text: str):
    """Return (start, end) line bounds of CreateWebView's body, tolerant of return-type
    /pointer formatting. Raises ValueError with a clear message if not found."""
    m = re.search(r"\bCreateWebView\s*\(", text)
    if m is None:
        raise ValueError("CreateWebView definition not found in WebView.cpp "
                         "(renamed or moved? update this checker)")
    open_paren = text.index("(", m.start())
    depth = 0
    pos = open_paren
    while pos < len(text):
        if text[pos] == "(":
            depth += 1
        elif text[pos] == ")":
            depth -= 1
            if depth == 0:
                break
        pos += 1
    brace = text.index("{", pos)
    depth = 0
    end = brace
    for pos in range(brace, len(text)):
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
            if depth == 0:
                end = pos
                break
    line_start = text.count("\n", 0, brace) + 1
    line_end = text.count("\n", 0, end) + 1
    return line_start, line_end


def main() -> int:
    path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_PATH
    raw = path.read_text(encoding="utf-8", errors="replace")
    code = strip_comments(raw)
    lines = code.splitlines()
    disabled = win_disabled_mask(lines)

    try:
        lo, hi = createwebview_scope(raw)
    except ValueError as exc:
        print(f"WebView.cpp: {exc}")
        return 1

    setref = [i + 1 for i, ln in enumerate(lines) if SETREF.match(ln.strip())]
    push = [i + 1 for i, ln in enumerate(lines) if PUSH.match(ln.strip())]
    # live (Windows-visible) code occurrences of the synchronous registration call
    call_re = re.compile(r"\baddScriptMessageHandler\(webView\)\s*;")
    calls = [i + 1 for i, ln in enumerate(lines)
             if call_re.search(ln) and not disabled[i]]
    pub_off = [n for n in setref + push if disabled[n - 1]]

    def in_scope(rows):
        return [n for n in rows if lo <= n <= hi]

    problems = []
    for name, rows in (("SetRefData(new WebViewRef(webView))", setref),
                       ("g_webviews.push_back(webView)", push)):
        found = in_scope(rows)
        if len(found) != 2:
            problems.append(f"expected exactly 2 real (non-comment) '{name}' statements in "
                            f"CreateWebView (success branch + FakeWebView fallback), found "
                            f"{found or 'none'}")
    if pub_off:
        problems.append(f"publish statements inside a #ifndef __WIN32__ region are compiled "
                        f"out on Windows and do not count: line(s) {pub_off}")
    if not calls:
        problems.append("no Windows-visible addScriptMessageHandler(webView) call found "
                        "(registration moved or the #ifndef __WIN32__ shape changed: "
                        "update this checker)")

    live_setref = [n for n in setref if lo <= n <= hi and not disabled[n - 1]]
    live_push = [n for n in push if lo <= n <= hi and not disabled[n - 1]]
    if calls:
        first_call = min(calls)
        for name, rows in (("SetRefData(new WebViewRef(webView))", live_setref),
                           ("g_webviews.push_back(webView)", live_push)):
            if not rows or min(rows) > first_call:
                problems.append(
                    f"ORDERING VIOLATION: no live '{name}' statement before the synchronous "
                    f"Windows addScriptMessageHandler(webView) call at line {first_call}; "
                    f"the registration guard's webview_ref() would treat the new view as "
                    f"dead and skip adding the 'wx' JS bridge")

    if problems:
        print("WebView.cpp: " + "\nWebView.cpp: ".join(problems))
        return 1
    print(f"{path}: Windows 'wx' bridge registration order verified "
          f"(publish at {sorted(live_setref + live_push)} precedes synchronous registration at "
          f"{sorted(set(calls))}; fallback pair published once per branch)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
