#!/usr/bin/env python3
"""Rules 1, 3 and 10 of the plan (§2) that a compiler cannot check, on every C++ file under src/.

  tools/lint/lint-specifics.py        exit 1 and list every finding

  os-header    a non-standard system header (<unistd.h>, <sys/*>, <alsa/*>, <X11/*>, <windows.h> …) outside
               base/os/<os>/ and platform/ (platform/shared itself is OS-neutral: only platform/shared/<os>/ may).
               SIMD intrinsics headers are allowed in base/simd/ only. Vendored third_party/ headers (VENDORED) are the
               same code on every OS and allowed anywhere; <clap/*> and <sixteen/*> only in plugin/.
  os-macro     __linux__, _WIN32, __APPLE__, __ANDROID__, __unix__ … outside base/os/<os>/ and platform/<target>/.
  arch-macro   __x86_64__, __arm__, __aarch64__, __ARM_NEON, __SSE2__ … outside base/ (Compiler.h, simd, rt).
  count        a literal track/pad/knob count (16, 6) as a bound or array size outside base/Limits.h and hal/Controls.h:
               `< 16`, `<= 16`, `[16]`, `== 16`, the same for 6.
  scope-pack   `(scene << 4) | track`-style packing or `& 15` (use base::Scope).
  ext-key      an "ext." or "native." string key outside hal/Controls.h.

A line that needs one carries `// lint-ok: <reason>` (a reason is mandatory).
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "src"

# third_party/ libraries built from source for every target, and the plug-in ABI headers (third_party/clap, the SDK's
# sixteen/ extension headers): plain C on every OS, allowed only in the CLAP host (src/plugin/).
VENDORED = {"zlib.h"}
VENDORED_PREFIXES = {"clap/": "plugin/", "sixteen/": "plugin/"}

STD_HEADERS = set("""
algorithm any array atomic barrier bit bitset cassert cctype cerrno cfenv cfloat charconv chrono cinttypes climits
clocale cmath codecvt compare complex concepts condition_variable coroutine csetjmp csignal cstdarg cstddef cstdint
cstdio cstdlib cstring ctime cuchar cwchar cwctype deque exception execution expected filesystem format forward_list
fstream functional future initializer_list iomanip ios iosfwd iostream istream iterator latch limits list locale map
memory memory_resource mutex new numbers numeric optional ostream queue random ranges ratio regex scoped_allocator
semaphore set shared_mutex source_location span sstream stack stdexcept stop_token streambuf string string_view
syncstream system_error thread tuple type_traits typeindex typeinfo unordered_map unordered_set utility valarray
variant vector version
""".split())
INTRINSICS = {"arm_neon.h", "emmintrin.h", "xmmintrin.h", "immintrin.h", "pmmintrin.h", "smmintrin.h"}

OS_MACRO = re.compile(r"\b(__linux__|__linux|_WIN32|_WIN64|__APPLE__|__MACH__|__ANDROID__|__unix__|__unix|"
                      r"__FreeBSD__|__gnu_linux__)\b")
ARCH_MACRO = re.compile(r"\b(__x86_64__|__i386__|__arm__|__aarch64__|__ARM_NEON__|__ARM_NEON|__SSE2__|__SSE__|"
                        r"_M_X64|_M_ARM64)\b")
SYS_INCLUDE = re.compile(r'^\s*#\s*include\s+<([^>]+)>')
QUOTED_OS_INCLUDE = re.compile(
    r'^\s*#\s*include\s+"(unistd\.h|windows\.h|dlfcn\.h|pthread\.h|fcntl\.h|(?:sys|linux|alsa|X11|wayland|EGL|GLES2?)/[^"]+)"'
)
COUNT = re.compile(r"((?<![<>])<=?|==|!=|(?<![<>-])>=?)\s*(16|6)\b(?!\.)|\[\s*(16|6)\s*\]")  # not << / >> / ->
SCOPE_PACK = re.compile(r"<<\s*4\s*\)\s*\||&\s*15\b|&\s*0x0?[fF]\b")
EXT_KEY = re.compile(r'"(ext|native)\.[a-z]')
OK = re.compile(r"//\s*lint-ok:\s*\S")
RAW_STR_START_RE = re.compile(r'R"([A-Za-z0-9_{}\[\]#<>%:;.?*+\-/^&|~!=,\']*)\(')


def os_folder(rel: str) -> bool:
    """base/os/<os>/ and platform/<target>/ (not platform/shared itself, which must stay OS-neutral)."""
    p = rel.split("/")
    if p[0] == "base" and len(p) > 2 and p[1] == "os" and p[2] not in ("",) and len(p) > 3:
        return True
    if p[0] == "platform" and len(p) > 2:
        if p[1] == "shared":
            return len(p) > 3 and p[2] in ("linux", "posix", "macos", "windows", "android")
        return True
    return False


def _is_digit_separator(line: str, idx: int) -> bool:
    if idx <= 0 or idx + 1 >= len(line):
        return False
    if line[idx - 1] not in "0123456789abcdefABCDEF" or line[idx + 1] not in "0123456789abcdefABCDEF":
        return False
    j = idx - 1
    while j >= 0 and (line[j].isalnum() or line[j] == "'"):
        j -= 1
    return line[j + 1].isdigit()


def strip_line(line: str, state: dict) -> tuple[str, str]:
    """Return (comment_stripped, code_only) for one line (carrying block-comment and raw-string state)."""
    cs_out, co_out = [], []
    i, n = 0, len(line)
    while i < n:
        raw_delim = state.get("raw_delim")
        if raw_delim is not None:
            marker = ")" + raw_delim + '"'
            end = line.find(marker, i)
            if end < 0:
                cs_out.append(line[i:])
                return "".join(cs_out), "".join(co_out)
            cs_out.append(line[i:end + len(marker)])
            state["raw_delim"] = None
            i = end + len(marker)
            continue
        if state.get("block"):
            end = line.find("*/", i)
            if end < 0:
                return "".join(cs_out), "".join(co_out)
            state["block"] = False
            i = end + 2
            continue
        if line.startswith("//", i):
            break
        if line.startswith("/*", i):
            state["block"] = True
            i += 2
            continue
        if line[i] == "R" and i + 1 < n and line[i + 1] == '"':
            rm = RAW_STR_START_RE.match(line, i)
            if rm:
                delim = rm.group(1)
                marker = ")" + delim + '"'
                end = line.find(marker, rm.end())
                co_out.append('""')
                if end < 0:
                    cs_out.append(line[i:])
                    state["raw_delim"] = delim
                    return "".join(cs_out), "".join(co_out)
                cs_out.append(line[i:end + len(marker)])
                i = end + len(marker)
                continue
        c = line[i]
        if c == "'" and _is_digit_separator(line, i):
            cs_out.append(c)
            co_out.append(c)
            i += 1
            continue
        if c in "\"'":
            j = i + 1
            while j < n and line[j] != c:
                j += 2 if line[j] == "\\" else 1
            end_idx = min(j + 1, n)
            cs_out.append(line[i:end_idx])
            co_out.append(c + c)
            i = end_idx
            continue
        cs_out.append(c)
        co_out.append(c)
        i += 1
    return "".join(cs_out), "".join(co_out)


def strip_code(line: str, state: dict) -> str:
    """The line without comments and string literals (block-comment state carried across lines)."""
    return strip_line(line, state)[1]


def main() -> int:
    findings = []
    for path in sorted(SRC.rglob("*")):
        if path.suffix not in (".h", ".cpp", ".inc", ".def") or not path.is_file():
            continue
        rel = path.relative_to(SRC).as_posix()
        in_os = os_folder(rel)
        in_base = rel.startswith("base/")
        count_exempt = rel in ("base/Limits.h", "hal/Controls.h")
        state = {}
        for n, raw in enumerate(path.read_text(errors="replace").splitlines(), 1):
            comment_stripped, code = strip_line(raw, state)
            if OK.search(raw):
                continue

            def flag(rule: str, what: str, rel_path: str = rel, line_no: int = n):
                findings.append(f"src/{rel_path}:{line_no}: {rule}: {what}")

            m = SYS_INCLUDE.match(comment_stripped)
            if m:
                h = m.group(1)
                if h in INTRINSICS:
                    if not rel.startswith("base/simd/") and not in_os:
                        flag("os-header", f"<{h}> outside base/simd")
                elif any(h.startswith(p) and rel.startswith(where) for p, where in VENDORED_PREFIXES.items()):
                    pass
                elif h not in STD_HEADERS and h not in VENDORED and not in_os:
                    flag("os-header", f"<{h}>")
                continue
            qm = QUOTED_OS_INCLUDE.match(comment_stripped)
            if qm and not in_os:
                flag("os-header", f'"{qm.group(1)}"')
                continue
            if OS_MACRO.search(code) and not in_os:
                flag("os-macro", OS_MACRO.search(code).group(1))
            if ARCH_MACRO.search(code) and not in_base and not in_os:
                flag("arch-macro", ARCH_MACRO.search(code).group(1))
            if not count_exempt and not in_os:
                c = COUNT.search(code)
                if c:
                    flag("count", c.group(0).strip() + " (use base/Limits.h)")
            if SCOPE_PACK.search(code):
                flag("scope-pack", SCOPE_PACK.search(code).group(0) + " (use base::Scope)")
            if rel != "hal/Controls.h":
                ext_m = EXT_KEY.search(comment_stripped)
                if ext_m:
                    flag("ext-key", ext_m.group(0))
    for f in findings:
        print(f)
    if findings:
        print(f"lint-specifics: {len(findings)} finding(s)", file=sys.stderr)
        return 1
    print("lint-specifics: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
