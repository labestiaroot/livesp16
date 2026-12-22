#!/usr/bin/env python3
"""MVVM & UI-layer discipline linter for SP16:LIVE (PR-F5).

  tools/lint/lint-mvvm.py [--root <dir>]

Rules enforced on src/gui/screens/ (.cpp, .h) and src/app/Bootstrap*.cpp:
  1. zero-mutable-static   No non-const, non-constexpr static variables in
                           src/gui/screens/ (override: `// mvvm-ok: <reason>`).
  2. no-engine-app-include No `#include "engine/..."`, `"app/..."`,
                           `<engine/...>`, or `<app/...>` in src/gui/screens/.
  3. god-file-cap          No file > 800 LOC in src/gui/screens/ or
                           src/app/Bootstrap*.cpp (pre-existing > 800 LOC files
                           are capped at their baseline LOC).
  4. no-raw-meter-bus      No `Meter::bus("...")` string-literal calls in
                           src/gui/screens/ (use `params::MeterBusId`).
"""
from __future__ import annotations

import argparse
import pathlib
import posixpath
import re
import sys

DEFAULT_ROOT = pathlib.Path(__file__).resolve().parents[2]
MAX_LOC = 800

# Pre-existing screen files > 800 LOC at PR-F5 baseline, capped at current LOC
# so they cannot grow and no new god-file can be introduced.
# PR-B1B: HomeScreen, MotionScreen and ProjectScreen are split into <= 500 LOC
# modules. HomeScreen's historical cap stays: tests/ci/test_lint_mvvm.py pins the
# 839-line baseline (SoD: tests/ are not edited here). The other two are gone.
GOD_FILE_ALLOWLIST: dict[str, int] = {
    "src/gui/screens/home/HomeScreen.cpp": 839,
}

# Pre-existing stateless null-object singleton in ProjectSource.cpp
# (`static UnavailableProjectSource unavailable; // rt-ok: message thread`).
# Any other non-const static variable (even in ProjectSource.cpp) is flagged.
STATIC_VAR_ALLOWLIST: set[tuple[str, str]] = {
    ("src/gui/screens/project/ProjectSource.cpp", "unavailable"),
}

MVVM_OK_RE = re.compile(r"//\s*mvvm-ok:\s*\S")
FORBIDDEN_INCLUDE_RE = re.compile(
    r'^\s*#\s*include\s*[<"]((?:engine|app)/[^">]+)[">]'
)
INCLUDE_ANY_RE = re.compile(r'^\s*#\s*include\s*[<"]([^">]+)[">]')
METER_BUS_STR_RE = re.compile(r'\bMeter\s*::\s*bus\s*\(\s*"')
METER_BUS_OPEN_EOL_RE = re.compile(r'\bMeter\s*::\s*bus\s*\(\s*$')

TOKEN_RE = re.compile(
    r"::|->|<=|>=|<<|>>|\.\.\.|[A-Za-z_]\w*|\d[\d']*(?:\.[\d']+)?[A-Za-z0-9_']*|[{}()\[\]<>;=,:*&.+\-/%|^~!?]"
)

RAW_STR_START_RE = re.compile(r'R"([A-Za-z0-9_{}\[\]#<>%:;.?*+\-/^&|~!=,\']*)\(')
LITERAL_TOKENS = {"true", "false", "nullptr", "NULL"}
IDENT_RE = re.compile(r"^[A-Za-z_]\w*$")
PARAM_TYPE_KEYWORDS = {
    "const",
    "volatile",
    "struct",
    "class",
    "union",
    "enum",
    "typename",
    "unsigned",
    "signed",
    "short",
    "long",
    "void",
    "bool",
    "char",
    "wchar_t",
    "char8_t",
    "char16_t",
    "char32_t",
    "int",
    "float",
    "double",
    "auto",
}


def _is_digit_separator(raw: str, idx: int) -> bool:
    if idx <= 0 or idx + 1 >= len(raw):
        return False
    if raw[idx - 1] not in "0123456789abcdefABCDEF" or raw[idx + 1] not in "0123456789abcdefABCDEF":
        return False
    j = idx - 1
    while j >= 0 and (raw[j].isalnum() or raw[j] == "'"):
        j -= 1
    return raw[j + 1].isdigit()


def strip_sources(lines: list[str]) -> tuple[list[str], list[str]]:
    """Return (comment_stripped_lines, code_only_lines) with 1:1 line count."""
    comment_stripped: list[str] = []
    code_only: list[str] = []
    in_block_comment = False
    raw_delim: str | None = None

    for raw in lines:
        # Fast path: most lines have no comments, quotes, or raw strings.
        if (
            not in_block_comment
            and raw_delim is None
            and "//" not in raw
            and "/*" not in raw
            and '"' not in raw
            and "'" not in raw
        ):
            comment_stripped.append(raw)
            code_only.append(raw)
            continue

        cs_out: list[str] = []
        co_out: list[str] = []
        i = 0
        n = len(raw)

        while i < n:
            if raw_delim is not None:
                marker = ")" + raw_delim + '"'
                end = raw.find(marker, i)
                if end < 0:
                    i = n
                    break
                raw_delim = None
                i = end + len(marker)
                continue

            if in_block_comment:
                end = raw.find("*/", i)
                if end < 0:
                    i = n
                    break
                in_block_comment = False
                i = end + 2
                continue

            if raw.startswith("//", i):
                break

            if raw.startswith("/*", i):
                in_block_comment = True
                i += 2
                continue

            # C++ raw string literal: R"delim(...)delim"
            if raw[i] == "R" and i + 1 < n and raw[i + 1] == '"':
                rm = RAW_STR_START_RE.match(raw, i)
                if rm:
                    delim = rm.group(1)
                    marker = ")" + delim + '"'
                    start_body = rm.end()
                    end = raw.find(marker, start_body)
                    co_out.append('""')
                    if end < 0:
                        cs_out.append(raw[i:])
                        raw_delim = delim
                        i = n
                        break
                    cs_out.append(raw[i : end + len(marker)])
                    i = end + len(marker)
                    continue

            c = raw[i]
            if c == "'" and _is_digit_separator(raw, i):
                cs_out.append(c)
                co_out.append(c)
                i += 1
                continue
            if c in ('"', "'"):
                j = i + 1
                while j < n and raw[j] != c:
                    j += 2 if raw[j] == "\\" else 1
                end_idx = min(j + 1, n)
                cs_out.append(raw[i:end_idx])
                co_out.append(c + c)
                i = end_idx
                continue

            cs_out.append(c)
            co_out.append(c)
            i += 1

        comment_stripped.append("".join(cs_out))
        code_only.append("".join(co_out))

    return comment_stripped, code_only


def tokenize_code(code_lines: list[str]) -> list[tuple[int, str]]:
    """Tokenize code-only lines into (1-based line_no, token) pairs."""
    tokens: list[tuple[int, str]] = []
    for line_no, line in enumerate(code_lines, 1):
        if not line.strip():
            continue
        # Preserve empty string/char markers as synthetic literal tokens.
        pos = 0
        n = len(line)
        while pos < n:
            if line.startswith('""', pos) or line.startswith("''", pos):
                tokens.append((line_no, '""' if line[pos] == '"' else "''"))
                pos += 2
                continue
            m = TOKEN_RE.match(line, pos)
            if m:
                tokens.append((line_no, m.group(0)))
                pos = m.end()
            else:
                pos += 1
    return tokens


def find_matching(
    tokens: list[tuple[int, str]], start: int, open_ch: str, close_ch: str
) -> int:
    """Return index of matching close_ch for open_ch at start, or -1."""
    depth = 0
    for idx in range(start, len(tokens)):
        tok = tokens[idx][1]
        if tok == open_ch:
            depth += 1
        elif tok == close_ch:
            depth -= 1
            if depth == 0:
                return idx
    return -1


def looks_like_literal_init(inner: list[str]) -> bool:
    """Return True if parenthesized initializer tokens are clearly value literals."""
    if not inner:
        return False
    first = inner[0]
    if first in ("+", "-") and len(inner) > 1:
        first = inner[1]
    if first in ('""', "''") or first in LITERAL_TOKENS:
        return True
    if first[0].isdigit():
        return True
    return False


def _find_matching_angle(tokens: list[str], start: int) -> int:
    """Return index of matching '>' (or '>>' closing this '<'), or -1."""
    depth = 0
    p_depth = 0
    b_depth = 0
    c_depth = 0
    for idx in range(start, len(tokens)):
        tok = tokens[idx]
        if tok == "(":
            p_depth += 1
        elif tok == ")":
            if p_depth > 0:
                p_depth -= 1
        elif tok == "[":
            b_depth += 1
        elif tok == "]":
            if b_depth > 0:
                b_depth -= 1
        elif tok == "{":
            c_depth += 1
        elif tok == "}":
            if c_depth > 0:
                c_depth -= 1
        elif p_depth == 0 and b_depth == 0 and c_depth == 0:
            if tok == "<":
                depth += 1
            elif tok == ">":
                depth -= 1
                if depth <= 0:
                    return idx
            elif tok == ">>":
                depth -= 2
                if depth <= 0:
                    return idx
    return -1


def _find_matching_str(
    tokens: list[str], start: int, open_ch: str, close_ch: str
) -> int:
    """Return index of matching close_ch for open_ch at start in token strings."""
    depth = 0
    for idx in range(start, len(tokens)):
        tok = tokens[idx]
        if tok == open_ch:
            depth += 1
        elif tok == close_ch:
            depth -= 1
            if depth == 0:
                return idx
    return -1


def _split_top_level_commas(tokens: list[str]) -> list[list[str]]:
    """Split a parenthesized token list on top-level commas."""
    items: list[list[str]] = []
    cur: list[str] = []
    p_depth = 0
    b_depth = 0
    c_depth = 0
    a_depth = 0
    for tok in tokens:
        if tok == "(":
            p_depth += 1
        elif tok == ")":
            if p_depth > 0:
                p_depth -= 1
        elif tok == "[":
            b_depth += 1
        elif tok == "]":
            if b_depth > 0:
                b_depth -= 1
        elif tok == "{":
            c_depth += 1
        elif tok == "}":
            if c_depth > 0:
                c_depth -= 1
        elif p_depth == 0 and b_depth == 0 and c_depth == 0:
            if tok == "<":
                a_depth += 1
            elif tok == ">":
                if a_depth > 0:
                    a_depth -= 1
            elif tok == ">>":
                if a_depth > 0:
                    a_depth = max(0, a_depth - 2)
            elif tok == "," and a_depth == 0:
                items.append(cur)
                cur = []
                continue
        cur.append(tok)
    items.append(cur)
    return items


def _is_type_like_atom(atom: list[str]) -> bool:
    """Heuristic for whether a single-atom prefix of && looks like a C++ type."""
    if len(atom) > 1:
        return True
    name = atom[0]
    return name[0].isupper() or name.endswith("_t")


def _item_looks_like_param(item: list[str]) -> bool:
    """Return True if a single comma-separated item looks like a C++ parameter."""
    if not item:
        return False
    if item == ["..."]:
        return True

    # Check for top-level '=' (default parameter value).
    p_depth = 0
    b_depth = 0
    c_depth = 0
    a_depth = 0
    for idx, tok in enumerate(item):
        if tok == "(":
            p_depth += 1
        elif tok == ")":
            if p_depth > 0:
                p_depth -= 1
        elif tok == "[":
            b_depth += 1
        elif tok == "]":
            if b_depth > 0:
                b_depth -= 1
        elif tok == "{":
            c_depth += 1
        elif tok == "}":
            if c_depth > 0:
                c_depth -= 1
        elif p_depth == 0 and b_depth == 0 and c_depth == 0:
            if tok == "<":
                a_depth += 1
            elif tok == ">":
                if a_depth > 0:
                    a_depth -= 1
            elif tok == ">>":
                if a_depth > 0:
                    a_depth = max(0, a_depth - 2)
            elif tok == "=" and a_depth == 0:
                return _item_looks_like_param(item[:idx])

    # Parse item into top-level structural chunks.
    chunks: list[tuple[str, list[str]]] = []
    idx = 0
    n = len(item)
    while idx < n:
        tok = item[idx]
        if tok == "(":
            end = _find_matching_str(item, idx, "(", ")")
            if end < 0:
                chunks.append(("OP", [tok]))
                idx += 1
            else:
                chunks.append(("PAREN", item[idx + 1 : end]))
                idx = end + 1
        elif tok == "[":
            end = _find_matching_str(item, idx, "[", "]")
            if end < 0:
                chunks.append(("OP", [tok]))
                idx += 1
            else:
                chunks.append(("BRACKET", item[idx + 1 : end]))
                idx = end + 1
        elif tok == "{":
            end = _find_matching_str(item, idx, "{", "}")
            if end < 0:
                chunks.append(("OP", [tok]))
                idx += 1
            else:
                chunks.append(("BRACE", item[idx + 1 : end]))
                idx = end + 1
        elif tok in PARAM_TYPE_KEYWORDS:
            chunks.append(("KW", [tok]))
            idx += 1
        elif IDENT_RE.match(tok):
            atom = [tok]
            idx += 1
            while idx < n:
                if (
                    item[idx] == "::"
                    and idx + 1 < n
                    and IDENT_RE.match(item[idx + 1])
                ):
                    atom.extend(["::", item[idx + 1]])
                    idx += 2
                elif item[idx] == "<":
                    end_a = _find_matching_angle(item, idx)
                    if end_a < 0:
                        break
                    atom.extend(item[idx : end_a + 1])
                    idx = end_a + 1
                else:
                    break
            chunks.append(("ATOM", atom))
        else:
            chunks.append(("OP", [tok]))
            idx += 1

    cn = len(chunks)
    for cidx, (kind, payload) in enumerate(chunks):
        if kind == "KW":
            kw = payload[0]
            if kw == "void":
                return True
            if cidx + 1 < cn:
                next_kind, next_payload = chunks[cidx + 1]
                if next_kind in ("PAREN", "BRACE"):
                    if (
                        next_kind == "PAREN"
                        and next_payload
                        and next_payload[0] in ("*", "&")
                    ):
                        return True
                    continue
            return True

        if kind == "ATOM":
            if cidx + 1 < cn:
                next_kind, next_payload = chunks[cidx + 1]
                if next_kind == "ATOM":
                    return True
                if (
                    next_kind == "PAREN"
                    and next_payload
                    and (next_payload[0] in ("*", "&") or "::" in next_payload)
                    and cidx + 2 < cn
                    and chunks[cidx + 2][0] in ("PAREN", "BRACKET")
                ):
                    return True

        if kind == "OP" and payload[0] in ("*", "&") and cidx > 0:
            prev_kind, prev_payload = chunks[cidx - 1]
            if prev_kind not in ("ATOM", "KW"):
                continue
            # Trailing '*' or '&' (e.g., `Foo*`, `Foo&`) is a parameter declarator.
            if cidx == cn - 1:
                return True
            next_kind, next_payload = chunks[cidx + 1]
            if payload[0] == "&" and next_kind == "OP" and next_payload[0] == "&":
                # Rvalue ref `Type&& name` vs logical AND `flag1 && flag2`.
                if cidx + 2 == cn - 1 and chunks[cidx + 2][0] == "ATOM":
                    if _is_type_like_atom(prev_payload):
                        return True
                elif cidx + 1 == cn - 1:
                    return True
                continue
            if next_kind == "ATOM":
                return True

    return False


def looks_like_param_list(inner: list[str]) -> bool:
    """Return True if parenthesized tokens resemble a C++ function parameter list."""
    if not inner:
        return True
    return any(_item_looks_like_param(item) for item in _split_top_level_commas(inner))


def check_rule1_mutable_statics(
    rel: str,
    raw_lines: list[str],
    code_lines: list[str],
    findings: list[tuple[str, int, str, str]],
) -> None:
    """Flag non-const, non-constexpr static variable declarations."""
    if not any("static" in line for line in code_lines):
        return
    tokens = tokenize_code(code_lines)
    n = len(tokens)
    i = 0

    while i < n:
        line_no, tok = tokens[i]
        if tok != "static":
            i += 1
            continue

        # Check backward in the current statement for const/constexpr/constinit
        # (e.g., `const static int x = 0;`).
        has_const_decl = False
        has_constexpr = False
        b = i - 1
        p_depth = 0
        b_depth = 0
        a_depth = 0
        saw_star = False
        while b >= 0:
            btok = tokens[b][1]
            if btok == ")":
                p_depth += 1
            elif btok == "(":
                if p_depth == 0:
                    break
                p_depth -= 1
            elif btok == "]":
                b_depth += 1
            elif btok == "[":
                if b_depth == 0:
                    break
                b_depth -= 1
            elif btok == ">" and p_depth == 0 and b_depth == 0:
                a_depth += 1
            elif btok == ">>" and p_depth == 0 and b_depth == 0:
                a_depth += 2
            elif btok == "<" and p_depth == 0 and b_depth == 0:
                if a_depth > 0:
                    a_depth -= 1
            elif p_depth == 0 and b_depth == 0 and a_depth == 0:
                if btok in (";", "{", "}", ":"):
                    break
                if btok == "constexpr":
                    has_constexpr = True
                elif btok == "const":
                    if not saw_star:
                        has_const_decl = True
                elif btok == "*":
                    saw_star = True
            b -= 1

        # Scan forward through decl-specifiers and declarator.
        j = i + 1
        p_depth = 0
        b_depth = 0
        a_depth = 0
        last_ident = ""
        decl_line = line_no
        saw_operator = False
        is_variable = False
        found_end = False

        while j < n:
            jline, jtok = tokens[j]
            if p_depth == 0 and b_depth == 0 and a_depth == 0:
                if jtok == "constexpr":
                    has_constexpr = True
                    j += 1
                    continue
                if jtok == "constinit":
                    j += 1
                    continue
                if jtok == "const":
                    has_const_decl = True
                    j += 1
                    continue
                if jtok == "*":
                    has_const_decl = False
                    j += 1
                    continue

                if jtok in ("struct", "class", "union", "enum"):
                    # Skip optional tag and anonymous/inline definition `{ ... }`.
                    k = j + 1
                    while k < n and tokens[k][1] not in ("{", ";", "=", "("):
                        if re.match(r"^[A-Za-z_]\w*$", tokens[k][1]):
                            last_ident = tokens[k][1]
                            decl_line = tokens[k][0]
                        k += 1
                    if k < n and tokens[k][1] == "{":
                        end_brace = find_matching(tokens, k, "{", "}")
                        if end_brace < 0:
                            break
                        j = end_brace + 1
                        continue

                if jtok == "operator":
                    saw_operator = True
                    j += 1
                    continue

                if jtok == "<":
                    a_depth += 1
                    j += 1
                    continue

                if jtok in (";", "=", "{", "["):
                    if not saw_operator:
                        is_variable = True
                    found_end = True
                    break

                if jtok == "(":
                    close_p = find_matching(tokens, j, "(", ")")
                    if close_p < 0:
                        break
                    inner = [t[1] for t in tokens[j + 1 : close_p]]
                    after = close_p + 1

                    # Function pointer variable: `static void (*fp)(int) = ...;`
                    if after < n and tokens[after][1] == "(":
                        close_p2 = find_matching(tokens, after, "(", ")")
                        if close_p2 >= 0:
                            post = close_p2 + 1
                            if post < n and tokens[post][1] in ("=", ";"):
                                if inner and inner[0] in ("*", "&"):
                                    for t in inner[1:]:
                                        if re.match(r"^[A-Za-z_]\w*$", t):
                                            last_ident = t
                                            break
                                    is_variable = True
                                    found_end = True
                                    break

                    # Skip trailing function qualifiers (`const`, `noexcept`, `-> ...`).
                    k = after
                    saw_fn_qual = False
                    while k < n and tokens[k][1] not in (";", "{", "="):
                        ktok = tokens[k][1]
                        if ktok in ("const", "noexcept", "override", "final", "->"):
                            saw_fn_qual = True
                        if ktok == "(":
                            cp = find_matching(tokens, k, "(", ")")
                            if cp < 0:
                                break
                            k = cp + 1
                            continue
                        k += 1

                    if k < n and tokens[k][1] == "{":
                        is_variable = False
                        found_end = True
                        break
                    if k < n and tokens[k][1] == "=":
                        if k + 1 < n and tokens[k + 1][1] in ("delete", "default"):
                            is_variable = False
                        else:
                            is_variable = True
                        found_end = True
                        break
                    if k < n and tokens[k][1] == ";":
                        if saw_fn_qual or (
                            not looks_like_literal_init(inner)
                            and looks_like_param_list(inner)
                        ):
                            is_variable = False
                        else:
                            is_variable = True
                        found_end = True
                        break
                    found_end = True
                    break

                if re.match(r"^[A-Za-z_]\w*$", jtok):
                    last_ident = jtok
                    decl_line = jline
            else:
                if jtok == "(":
                    p_depth += 1
                elif jtok == ")":
                    if p_depth > 0:
                        p_depth -= 1
                elif jtok == "[":
                    b_depth += 1
                elif jtok == "]":
                    if b_depth > 0:
                        b_depth -= 1
                elif p_depth == 0 and b_depth == 0:
                    if jtok == "<":
                        a_depth += 1
                    elif jtok == ">":
                        if a_depth > 0:
                            a_depth -= 1
                    elif jtok == ">>":
                        if a_depth > 0:
                            a_depth = max(0, a_depth - 2)
            j += 1

        has_const = has_constexpr or has_const_decl
        if found_end and is_variable and not has_const:
            if (rel, last_ident) not in STATIC_VAR_ALLOWLIST:
                has_opt_out = MVVM_OK_RE.search(raw_lines[line_no - 1]) or (
                    1 <= decl_line <= len(raw_lines)
                    and MVVM_OK_RE.search(raw_lines[decl_line - 1])
                )
                if not has_opt_out:
                    name_desc = f"'{last_ident}'" if last_ident else "declaration"
                    findings.append(
                        (
                            rel,
                            line_no,
                            "zero-mutable-static",
                            f"non-const static variable {name_desc} in UI screen "
                            "(move state to ViewModel/host or mark static const/constexpr)",
                        )
                    )
        i += 1


def check_rule2_includes(
    rel: str,
    comment_stripped: list[str],
    findings: list[tuple[str, int, str, str]],
) -> None:
    """Flag direct or relative #include of engine/ or app/ headers in src/gui/screens/."""
    rel_dir = posixpath.dirname(rel)
    for line_no, line in enumerate(comment_stripped, 1):
        m = FORBIDDEN_INCLUDE_RE.match(line)
        if m:
            findings.append(
                (
                    rel,
                    line_no,
                    "no-engine-app-include",
                    f"forbidden direct include '{m.group(1)}' in UI screen",
                )
            )
            continue
        am = INCLUDE_ANY_RE.match(line)
        if am:
            inc = am.group(1).replace("\\", "/")
            if inc.startswith(("./", "../")) or ".." in inc.split("/"):
                resolved = posixpath.normpath(posixpath.join(rel_dir, inc))
                if (
                    resolved.startswith(("src/engine/", "src/app/", "engine/", "app/"))
                    or "../engine/" in inc
                    or "../app/" in inc
                ):
                    findings.append(
                        (
                            rel,
                            line_no,
                            "no-engine-app-include",
                            f"forbidden relative include '{inc}' in UI screen",
                        )
                    )


def check_rule3_god_file(
    rel: str,
    line_count: int,
    findings: list[tuple[str, int, str, str]],
) -> None:
    """Enforce <= 800 LOC ceiling (or baseline cap for allowlisted files)."""
    ceiling = GOD_FILE_ALLOWLIST.get(rel, MAX_LOC)
    if line_count > ceiling:
        findings.append(
            (
                rel,
                line_count,
                "god-file-cap",
                f"file has {line_count} LOC (limit {ceiling})",
            )
        )


def check_rule4_meter_bus(
    rel: str,
    code_lines: list[str],
    findings: list[tuple[str, int, str, str]],
) -> None:
    """Flag raw Meter::bus(\"...\") string-literal calls in src/gui/screens/."""
    n = len(code_lines)
    for idx, line in enumerate(code_lines):
        line_no = idx + 1
        if METER_BUS_STR_RE.search(line):
            findings.append(
                (
                    rel,
                    line_no,
                    "no-raw-meter-bus",
                    'raw Meter::bus("...") string literal; use params::MeterBusId',
                )
            )
            continue
        if METER_BUS_OPEN_EOL_RE.search(line):
            k = idx + 1
            while k < n and not code_lines[k].strip():
                k += 1
            if k < n and code_lines[k].lstrip().startswith('"'):
                findings.append(
                    (
                        rel,
                        line_no,
                        "no-raw-meter-bus",
                        'raw Meter::bus("...") string literal; use params::MeterBusId',
                    )
                )


def collect_targets(root: pathlib.Path) -> tuple[list[pathlib.Path], list[pathlib.Path]]:
    """Return (screen_files, bootstrap_files) sorted deterministically."""
    screens_dir = root / "src" / "gui" / "screens"
    screen_files: list[pathlib.Path] = []
    if screens_dir.is_dir():
        screen_files = sorted(
            p
            for p in screens_dir.rglob("*")
            if p.is_file() and p.suffix in (".cpp", ".h")
        )

    app_dir = root / "src" / "app"
    bootstrap_files: list[pathlib.Path] = []
    if app_dir.is_dir():
        bootstrap_files = sorted(
            p for p in app_dir.glob("Bootstrap*.cpp") if p.is_file()
        )

    return screen_files, bootstrap_files


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Enforce MVVM UI screen boundaries and god-file LOC caps."
    )
    parser.add_argument(
        "--root",
        type=pathlib.Path,
        default=DEFAULT_ROOT,
        help="Repository root directory (defaults to repo root from script path).",
    )
    args = parser.parse_args(argv)
    root = args.root.resolve()

    screen_files, bootstrap_files = collect_targets(root)
    findings: list[tuple[str, int, str, str]] = []
    scanned_paths: set[pathlib.Path] = set()

    for path in screen_files:
        scanned_paths.add(path)
        rel = path.relative_to(root).as_posix()
        raw_lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        comment_stripped, code_only = strip_sources(raw_lines)

        check_rule1_mutable_statics(rel, raw_lines, code_only, findings)
        check_rule2_includes(rel, comment_stripped, findings)
        check_rule3_god_file(rel, len(raw_lines), findings)
        check_rule4_meter_bus(rel, code_only, findings)

    for path in bootstrap_files:
        if path in scanned_paths:
            continue
        scanned_paths.add(path)
        rel = path.relative_to(root).as_posix()
        raw_lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        check_rule3_god_file(rel, len(raw_lines), findings)

    findings.sort(key=lambda item: (item[0], item[1], item[2], item[3]))
    for rel, line_no, rule, msg in findings:
        print(f"{rel}:{line_no}: {rule}: {msg}")

    if findings:
        return 1

    print(f"lint-mvvm: ok ({len(scanned_paths)} files scanned, 0 findings)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
