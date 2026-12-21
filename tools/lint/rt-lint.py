#!/usr/bin/env python3
"""Real-time lint (plan §2 rule 5, §7: real-time code never allocates, locks, blocks, logs or touches files).

  tools/lint/rt-lint.py [files...]     default: every file of the real-time modules (src/engine, src/dsp, src/fx, the CLAP host's audio side,
                                  the secondary-device bridge src/audio/bridge) and of base/rt (the hand-off primitives)

Flags, in code (comments and string literals are ignored): new, delete (not `= delete`), malloc/calloc/realloc/free,
std::make_unique/make_shared, push_back/emplace_back/resize/insert/reserve, std::string (not std::string_view),
std::function, std::mutex/lock_guard/unique_lock/scoped_lock/condition_variable, printf-family output, std::cout/cerr,
fopen/fwrite/ofstream/ifstream, throw. A line that needs one of them (message-thread set-up code living in
an engine file, start-up registration) carries `// rt-ok: <reason>`; a reason is mandatory.
"""
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
REALTIME_DIRS = ("src/engine/", "src/dsp/", "src/fx/", "src/base/rt/", "src/audio/bridge/",
                 # the CLAP host's audio side (the rest of src/plugin is message-thread code)
                 "src/plugin/clap/InstanceProcess.cpp", "src/plugin/clap/Events.", "src/plugin/adapters/")
EXCLUDED = ("src/base/rt/RealtimeContract.cpp",)  # the allocation hook itself
RULES = [
    (re.compile(r"\bnew\b"), "operator new"),
    (re.compile(r"\bdelete\b"), "operator delete"),  # `= delete` (deleted functions) is exempt, see main()
    (re.compile(r"\b(malloc|calloc|realloc|free)\s*\("), "C allocation"),
    (re.compile(r"\bmake_(unique|shared)\b"), "allocation (make_unique/make_shared)"),
    (re.compile(r"(?:\.|->)\s*(push_back|emplace_back|resize|insert|reserve|emplace)\s*\("), "container growth"),
    (re.compile(r"\bstd::(string|wstring)\b(?!_view)"), "std::string"),
    (re.compile(r"\bstd::function\b"), "std::function"),
    (re.compile(r"\bstd::(mutex|recursive_mutex|shared_mutex|condition_variable|lock_guard|unique_lock|scoped_lock)\b"), "lock"),
    (re.compile(r"\b(printf|fprintf|puts|fputs|perror)\s*\(|\bstd::(cout|cerr|clog)\b"), "logging / console I/O"),
    (re.compile(r"\b(fopen|fwrite|fread|fclose)\s*\(|\bstd::(ofstream|ifstream|fstream)\b"), "file I/O"),
    (re.compile(r"\bthrow\b"), "throw"),
]
OK = re.compile(r"//\s*rt-ok:\s*\S")


def _is_digit_separator(line: str, idx: int) -> bool:
    if idx <= 0 or idx + 1 >= len(line):
        return False
    if line[idx - 1] not in "0123456789abcdefABCDEF" or line[idx + 1] not in "0123456789abcdefABCDEF":
        return False
    j = idx - 1
    while j >= 0 and (line[j].isalnum() or line[j] == "'"):
        j -= 1
    return line[j + 1].isdigit()


def strip(line: str, state: dict) -> str:
    """Removes comments and string/char literals from one line (block-comment state carried across lines)."""
    out, i, n = [], 0, len(line)
    while i < n:
        if state["block"]:
            j = line.find("*/", i)
            if j < 0:
                return "".join(out)
            state["block"], i = False, j + 2
            continue
        c = line[i]
        if line.startswith("//", i):
            break
        if line.startswith("/*", i):
            state["block"], i = True, i + 2
            continue
        if c == "'" and _is_digit_separator(line, i):
            out.append(c)
            i += 1
            continue
        if c in "\"'":
            j = i + 1
            while j < n and line[j] != c:
                j += 2 if line[j] == "\\" else 1
            out.append(" ")
            i = j + 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def realtime_files() -> list:
    try:
        files = subprocess.run(["git", "ls-files", "-co", "--exclude-standard", "src"], cwd=ROOT, capture_output=True,
                               text=True, check=True).stdout.split()
    except (OSError, subprocess.CalledProcessError):
        files = [p.relative_to(ROOT).as_posix() for p in (ROOT / "src").rglob("*")]
    return [f for f in files if f.startswith(REALTIME_DIRS) and f.endswith((".h", ".hpp", ".c", ".cc", ".cpp", ".inc")) and f not in EXCLUDED and (ROOT / f).is_file()]


def main() -> int:
    files = sys.argv[1:] or realtime_files()
    problems, lines = [], 0
    for f in files:
        state = {"block": False}
        path = ROOT / f if not pathlib.Path(f).is_absolute() else pathlib.Path(f)
        for number, raw in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            lines += 1
            code = strip(raw, state)
            if not code.strip():
                continue
            hits = []
            for rule, what in RULES:
                if what == "operator delete":
                    cleaned = re.sub(
                        r"\boperator\s+delete(?:\s*\[\s*\])?\s*\([^;{}]*\)[^;{}]*=\s*delete\b|=\s*delete\b",
                        "",
                        code,
                    )
                    if re.search(r"\bdelete\b", cleaned):
                        hits.append(what)
                elif rule.search(code):
                    hits.append(what)
            if hits and not OK.search(raw):
                problems.append(f"{f}:{number}: {', '.join(hits)}: {raw.strip()}")
    for p in problems:
        print("rt-lint:", p)
    print(f"rt-lint: {len(files)} real-time files, {lines} lines, {len(problems)} findings "
          "(add `// rt-ok: <reason>` only for message-thread code)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
