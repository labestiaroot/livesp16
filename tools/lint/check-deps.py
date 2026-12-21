#!/usr/bin/env python3
"""Check the layer rules of plan §3.2 on every `#include "..."` under src/.

  tools/lint/check-deps.py            exit 1 and list every forbidden edge

A file's module is the longest matching prefix in MODULES (src/platform/shared/linux before src/platform/shared before
src/platform/<p>). It may include headers of the modules listed for it, and its own module. Includes of modules that do
not exist yet are still checked, so the table holds from the first line of each new module.
"""
import pathlib
import posixpath
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "src"

L0_4 = ["base", "hal", "dsp", "presets", "model", "params", "fx", "engine", "edit", "audio", "midi", "sync", "plugin", "services"]
KNOWN_SRC_PREFIXES = set(L0_4) | {"domain", "surface", "viewmodel", "gui", "app", "platform"}
OS_SUBDIRS = ("linux", "posix", "windows", "macos", "android")
SCAN_EXTS = (".h", ".hpp", ".c", ".cc", ".cpp", ".cxx", ".inc", ".def")

# module → modules it may include (besides itself). "base/os" is the OS boundary inside base.
RULES = {
    "base/os": ["base/os", "base/Compiler.h", "base/Result.h"],
    "base": ["base"],
    "hal": ["base"],
    "dsp": ["base"],
    "presets": ["base"],
    "model": ["base"],
    "params": ["base", "model"],
    "fx": ["base", "dsp", "params"],
    "engine": ["base", "dsp", "fx", "model", "params"],
    "edit": ["base", "model", "params"],
    "audio": ["base", "hal", "dsp", "engine"],
    "midi": ["base", "hal", "engine"],
    "sync": ["base", "hal", "engine"],
    "plugin": ["base", "hal", "engine", "presets"],
    "services": ["base", "hal", "model", "params", "edit", "dsp"],
    "domain": L0_4,
    "surface": ["base", "hal", "domain"],
    "viewmodel": ["base", "model", "params", "domain"],
    "gui": ["base", "viewmodel", "params", "hal"],
    "app": L0_4 + ["domain", "surface", "viewmodel", "gui", "platform"],
    "platform/shared/linux": ["base", "hal", "platform/shared"],
    "platform/shared/posix": ["base", "hal", "platform/shared"],
    "platform/shared/windows": ["base", "hal", "platform/shared"],
    "platform/shared/macos": ["base", "hal", "platform/shared"],
    "platform/shared/android": ["base", "hal", "platform/shared"],
    "platform/shared": ["base", "hal"],
    "platform/*": ["base", "hal", "platform/shared"],  # platform/<p>: also its own folder
}

COMMENT_OR_STRING_RE = re.compile(
    r'R"([^\s()\\]{0,16})\([\s\S]*?\)\1"'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|\b\d(?:[0-9a-fA-FxXbBoO]|'(?=[0-9a-fA-F]))*"
    r"|'(?:\\.|[^'\\\n])*'"
    r"|//[^\n]*"
    r"|/\*[\s\S]*?\*/"
)
INCLUDE = re.compile(r'^\s*#\s*include\s*(?:"([^"]+)"|<([^>]+)>)')


def strip_comments(source: str) -> str:
    def _replace(match: re.Match[str]) -> str:
        tok = match.group(0)
        if tok.startswith("//"):
            return ""
        if tok.startswith("/*"):
            return "\n" * tok.count("\n") if "\n" in tok else " "
        return tok

    return COMMENT_OR_STRING_RE.sub(_replace, source)


def module_of(rel: str) -> str:
    """Module key for a path relative to src/."""
    parts = rel.split("/")
    if parts[0] == "base" and len(parts) > 1 and parts[1] == "os":
        return "base/os"
    if parts[0] == "platform":
        if len(parts) > 2 and parts[1] == "shared":
            if parts[2] in OS_SUBDIRS:
                return f"platform/shared/{parts[2]}"
            return "platform/shared"
        if len(parts) > 1:
            return "platform/" + parts[1]
    return parts[0]


def resolve_include(rel: str, inc: str, is_angle: bool) -> str | None:
    inc_norm = inc.replace("\\", "/")
    if is_angle:
        if "/" not in inc_norm:
            return None
        norm = posixpath.normpath(inc_norm)
        top = norm.split("/", 1)[0]
        if top not in KNOWN_SRC_PREFIXES:
            return None
        return norm

    rel_dir = posixpath.dirname(rel)
    if inc_norm.startswith(("./", "../")):
        return posixpath.normpath(posixpath.join(rel_dir, inc_norm) if rel_dir else inc_norm)

    if "/" not in inc_norm:  # a sibling header without a path (generated .inc next to the file)
        return None

    if rel_dir:
        candidate_rel = posixpath.normpath(posixpath.join(rel_dir, inc_norm))
        if (SRC / candidate_rel).is_file():
            return candidate_rel
        if rel_dir == "platform/shared" and inc_norm.split("/", 1)[0] in OS_SUBDIRS:
            return candidate_rel

    return posixpath.normpath(inc_norm)


def allowed(src_module: str, target: str) -> bool:
    # platform/shared is OS-neutral: it never includes its OS sub-folders.
    if src_module == "platform/shared" and any(
        target == f"platform/shared/{os_name}" or target.startswith(f"platform/shared/{os_name}/")
        for os_name in OS_SUBDIRS
    ):
        return False
    if src_module.startswith("platform/shared/"):
        src_os = src_module.split("/", 2)[2]
        if src_os in OS_SUBDIRS and any(
            other_os != src_os
            and (target == f"platform/shared/{other_os}" or target.startswith(f"platform/shared/{other_os}/"))
            for other_os in OS_SUBDIRS
        ):
            return False
    if target == src_module or target.startswith(src_module + "/"):
        return True
    key = "platform/*" if src_module.startswith("platform/") and not src_module.startswith("platform/shared") \
        else src_module
    return any(target == r or target.startswith(r + "/") for r in RULES.get(key, []))


def main() -> int:
    errors = []
    for path in sorted(SRC.rglob("*")):
        if path.suffix not in SCAN_EXTS or not path.is_file():
            continue
        rel = path.relative_to(SRC).as_posix()
        mod = module_of(rel)
        cleaned = strip_comments(path.read_text(errors="replace"))
        for n, line in enumerate(cleaned.splitlines(), 1):
            m = INCLUDE.match(line)
            if not m:
                continue
            inc = m.group(1) if m.group(1) is not None else m.group(2)
            is_angle = m.group(2) is not None
            target = resolve_include(rel, inc, is_angle)
            if target is None:
                continue
            if not allowed(mod, target):
                errors.append(f"src/{rel}:{n}: {mod} may not include {inc} (resolved: {target})")
    for e in errors:
        print(e)
    if errors:
        print(f"check-deps: {len(errors)} forbidden include(s)", file=sys.stderr)
        return 1
    print("check-deps: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
