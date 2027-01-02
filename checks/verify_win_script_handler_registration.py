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
- The success pair DOMINATES the synchronous addScriptMessageHandler(webView)
  call: Windows-visible (every enclosing preprocessor arm compiles on MSVC),
  positioned before the FIRST Windows-visible occurrence of the call, and not
  swallowed inside a sibling block that closes before the call -- a pair wrapped
  in an `if (...) { ... }` that finished first does not run on every path that
  reaches the registration.
- That synchronous call site must exist Windows-visible inside CreateWebView.
- Any publish or registration line whose Windows visibility cannot be decided
  (an #if/#ifdef condition this file's table does not know) is a hard error:
  the checker must be updated, not made to guess.

Run from anywhere: python3 checks/verify_win_script_handler_registration.py
[<WebView.cpp>]
"""
import re
import sys
from pathlib import Path

DEFAULT_PATH = Path(__file__).resolve().parents[1] / "src/slic3r/GUI/Widgets/WebView.cpp"

SETREF = re.compile(r"^webView->SetRefData\(new WebViewRef\(webView\)\);$")
PUSH = re.compile(r"^g_webviews\.push_back\(webView\);$")
CALL = re.compile(r"\baddScriptMessageHandler\(webView\)\s*;")

# Three-state answers to "does MSVC compile this line": "on", "off", "unk".
# Condition vocabulary for WebView.cpp-style platform gating.
WIN_YES = {"__WIN32__", "_WIN32", "__WXMSW__", "WIN32"}
WIN_NO = {"__WXOSX__", "__APPLE__", "__linux__", "__WXGTK__", "__WXMAC__", "0", "FALSE"}


def _neg(s):
    return {"on": "off", "off": "on", "unk": "unk"}[s]


def _and(a, b):
    if "off" in (a, b):
        return "off"
    return "unk" if "unk" in (a, b) else "on"


def _or(a, b):
    if "on" in (a, b):
        return "on"
    return "unk" if "unk" in (a, b) else "off"


def classify_cond(cond: str) -> str:
    """Windows value of `#ifdef <cond>` / `#if <cond>` for simple single-macro
    or negated conditions; 'unk' for anything richer (fail loud, not vacuous)."""
    c = cond.strip()
    if c in ("0", "FALSE"):
        return "off"
    neg = re.fullmatch(r"!\s*defined\s*\(\s*(\w+)\s*\)|!\s*(\w+)", c)
    if neg:
        name = neg.group(1) or neg.group(2)
        if name in WIN_YES:
            return "off"
        if name in WIN_NO:
            return "on"
        return "unk"
    pos = re.fullmatch(r"defined\s*\(\s*(\w+)\s*\)|(\w+)", c)
    if pos:
        name = pos.group(1) or pos.group(2)
        if name in WIN_YES:
            return "on"
        if name in WIN_NO:
            return "off"
    return "unk"


def strip_comments(text: str) -> str:
    """Blank out /* */ block comments and // line comments, keeping line
    structure (offsets as line numbers). One alternation so the two comment
    forms interact the way C's tokenizer reads them: whichever opener comes
    first wins, so a '/*' inside a line comment stays inert and a '//' inside a
    block comment is consumed with it. Block comments collapse to the same
    number of newlines so every statement keeps its own line."""
    return re.sub(r"/\*.*?\*/|//[^\n]*",
                  lambda m: "\n" * m.group(0).count("\n"),
                  text, flags=re.S)


def win_visibility(lines):
    """Per-line 'on'/'off'/'unk': is this line Windows-compiled code?

    Tracks #ifdef/#ifndef/#if/#elif/#else/#endif nesting. An #else arm mirrors the
    negation of the accumulated conditions, so in a Win-first chain
    (#ifdef __WIN32__ / #elif ... / #else) the else arm is correctly 'off' --
    Windows took the first arm. Unknown conditions stay 'unk' and are the
    caller's problem; a line is 'off' if ANY enclosing arm is 'off', 'unk' if any
    unclosed-but-unknown (conservative: never counted as live)."""
    out = []
    stack = []  # each: {"cur": arm value AND chain-reachability folded, "any_true": OR of seen arms}
    cond_re = re.compile(r"^\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)$")
    for line in lines:
        m = cond_re.match(line)
        if m:
            kind, rest = m.group(1), m.group(2).strip()
            if kind in ("ifdef", "if"):
                val = classify_cond(rest)
                stack.append({"cur": val, "any_true": val})
            elif kind == "ifndef":
                val = _neg(classify_cond(rest))
                stack.append({"cur": val, "any_true": val})
            elif kind == "elif":
                if stack:
                    val = classify_cond(rest)
                    # reached only when every earlier arm was false on Windows
                    stack[-1]["cur"] = _and(_neg(stack[-1]["any_true"]), val)
                    stack[-1]["any_true"] = _or(stack[-1]["any_true"], val)
            elif kind == "else":
                if stack:
                    stack[-1]["cur"] = _neg(stack[-1]["any_true"])
                    stack[-1]["any_true"] = "on"
            elif kind == "endif":
                if stack:
                    stack.pop()
        state = "on"
        for frame in stack:
            state = _and(state, frame["cur"])
        out.append(state)
    return out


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


def brace_blocks(lines, lo, hi):
    """(start_line, end_line) of every {...} block opened INSIDE the CreateWebView
    body (lo is the body's own opening brace line and is not recorded). Braces in
    string literals are not modelled; no such brace occurs in this body today."""
    blocks = []
    stack = []
    for i in range(lo, hi):  # 0-based i covers lines lo+1 .. hi
        line = lines[i]
        if line.lstrip().startswith("#"):
            continue
        for ch in line:
            if ch == "{":
                stack.append(i + 1)
            elif ch == "}":
                if stack:
                    blocks.append((stack.pop(), i + 1))
    return blocks


def main() -> int:
    path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_PATH
    raw = path.read_text(encoding="utf-8", errors="replace")
    code = strip_comments(raw)
    lines = code.splitlines()
    vis = win_visibility(lines)

    try:
        lo, hi = createwebview_scope(raw)
    except ValueError as exc:
        print(f"WebView.cpp: {exc}")
        return 1

    in_scope = lambda n: lo <= n <= hi
    setref = [i + 1 for i, ln in enumerate(lines) if SETREF.match(ln.strip()) and in_scope(i + 1)]
    push = [i + 1 for i, ln in enumerate(lines) if PUSH.match(ln.strip()) and in_scope(i + 1)]
    call_all = [i + 1 for i, ln in enumerate(lines) if CALL.search(ln) and in_scope(i + 1)]

    problems = []
    for name, rows in (("SetRefData(new WebViewRef(webView))", setref),
                       ("g_webviews.push_back(webView)", push)):
        if len(rows) != 2:
            problems.append(f"expected exactly 2 real (non-comment) '{name}' statements in "
                            f"CreateWebView (success branch + FakeWebView fallback), found "
                            f"{rows or 'none'}")

    off_pub = [n for n in setref + push if vis[n - 1] == "off"]
    unk_pub = [n for n in setref + push if vis[n - 1] == "unk"]
    if off_pub:
        problems.append(f"publish statement(s) at line(s) {sorted(off_pub)} sit inside a "
                        f"preprocessor region MSVC does not compile: they never publish the "
                        f"view on Windows")
    if unk_pub:
        problems.append(f"cannot decide Windows visibility of publish statement(s) at "
                        f"line(s) {sorted(unk_pub)} (unknown #if/#ifdef condition): extend "
                        f"this checker's condition table instead of guessing")

    live_calls = [n for n in call_all if vis[n - 1] == "on"]
    unk_calls = [n for n in call_all if vis[n - 1] == "unk"]
    if unk_calls:
        problems.append(f"cannot decide Windows visibility of registration call(s) at "
                        f"line(s) {sorted(unk_calls)} (unknown #if/#ifdef condition): extend "
                        f"this checker's condition table instead of guessing")
    if not live_calls:
        problems.append("no Windows-visible addScriptMessageHandler(webView) call found "
                        "inside CreateWebView (registration moved or the preprocessor shape "
                        "changed: update this checker)")

    if live_calls:
        first_call = min(live_calls)
        blocks = brace_blocks(lines, lo, hi)
        for name, rows in (("SetRefData(new WebViewRef(webView))", setref),
                           ("g_webviews.push_back(webView)", push)):
            dominating, swallowed = [], []
            for n in rows:
                if n >= first_call:
                    continue
                if vis[n - 1] != "on":
                    continue
                if any(s <= n < e < first_call for s, e in blocks):
                    swallowed.append(n)
                else:
                    dominating.append(n)
            if not dominating:
                detail = ""
                if swallowed:
                    detail = (f" (line(s) {sorted(swallowed)} sit inside a block that closes "
                              f"before the call, so they do not run on every path reaching it)")
                problems.append(
                    f"ORDERING VIOLATION: no Windows-visible '{name}' dominates the "
                    f"synchronous addScriptMessageHandler(webView) call at line {first_call}"
                    f"{detail}; the registration guard's webview_ref() would treat the new "
                    f"view as dead and skip adding the 'wx' JS bridge")

    if problems:
        print("WebView.cpp: " + "\nWebView.cpp: ".join(problems))
        return 1
    print(f"{path}: Windows 'wx' bridge registration order verified "
          f"(publish dominates the synchronous registration at {sorted(set(live_calls))}: "
          f"{sorted(setref + push)}; fallback pair published once per branch)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
