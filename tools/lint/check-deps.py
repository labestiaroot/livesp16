#!/usr/bin/env python3
"""Check the layer rules of plan §3.2 on every `#include "..."` under src/.

  tools/lint/check-deps.py            exit 1 and list every forbidden edge

A file's module is the longest matching prefix in MODULES (src/platform/shared/linux before src/platform/shared before
src/platform/<p>). It may include headers of the modules listed for it, and its own module. Includes of modules that do
not exist yet are still checked, so the table holds from the first line of each new module.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "src"

L0_4 = ["base", "hal", "dsp", "presets", "model", "params", "fx", "engine", "edit", "audio", "midi", "sync", "plugin", "services"]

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
    "platform/shared": ["base", "hal"],
    "platform/*": ["base", "hal", "platform/shared"],  # platform/<p>: also its own folder
}

INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')


def module_of(rel: str) -> str:
    """Module key for a path relative to src/."""
    parts = rel.split("/")
    if parts[0] == "base" and len(parts) > 1 and parts[1] == "os":
        return "base/os"
    if parts[0] == "platform":
        if len(parts) > 2 and parts[1] == "shared":
            return "platform/shared/linux" if parts[2] == "linux" else "platform/shared"
        return "platform/" + parts[1]
    return parts[0]


def allowed(src_module: str, target: str) -> bool:
    # platform/shared is OS-neutral: it never includes its OS sub-folders.
    if src_module == "platform/shared" and target.startswith("platform/shared/linux"):
        return False
    if target == src_module or target.startswith(src_module + "/"):
        return True
    key = "platform/*" if src_module.startswith("platform/") and not src_module.startswith("platform/shared") \
        else src_module
    return any(target == r or target.startswith(r + "/") for r in RULES.get(key, []))


def main() -> int:
    errors = []
    for path in sorted(SRC.rglob("*")):
        if path.suffix not in (".h", ".cpp", ".inc", ".def") or not path.is_file():
            continue
        rel = path.relative_to(SRC).as_posix()
        mod = module_of(rel)
        for n, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
            m = INCLUDE.match(line)
            if not m:
                continue
            inc = m.group(1)
            if "/" not in inc:  # a sibling header without a path (generated .inc next to the file)
                continue
            if not allowed(mod, inc):
                errors.append(f"src/{rel}:{n}: {mod} may not include {inc}")
    for e in errors:
        print(e)
    if errors:
        print(f"check-deps: {len(errors)} forbidden include(s)", file=sys.stderr)
        return 1
    print("check-deps: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
