#!/usr/bin/env python3
"""tools/gen/gen_theme.py is strict (UID-050): the pinned tokens generate; an unknown token in a known
group, a missing token the UI uses, or an unknown top-level group fails the build. Ported from v1
tests/unit/ui/test_gen_theme.py."""
import copy
import json
import os
import pathlib
import subprocess
import sys
import tempfile

root = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
gen = root / "tools" / "gen" / "gen_theme.py"
tokens = json.loads((root / "resources" / "design" / "tokens.json").read_text(encoding="utf-8"))


def run(t: dict) -> subprocess.CompletedProcess:
    with tempfile.TemporaryDirectory() as d:
        src, dst = pathlib.Path(d) / "tokens.json", pathlib.Path(d) / "ThemeTokens.h"
        src.write_text(json.dumps(t), encoding="utf-8")
        r = subprocess.run([sys.executable, str(gen), str(src), str(dst)], capture_output=True, text=True)
        r.header = dst.read_text(encoding="utf-8") if dst.exists() else ""
        return r


failures = []
ok = run(tokens)
if ok.returncode != 0 or "elevation2Shadow" not in ok.header or "motionEase" not in ok.header or "dark" not in ok.header:
    failures.append(f"pinned tokens must generate: {ok.stderr}")
if "light" in tokens.get("color", {}) or "Palette light" in ok.header:
    failures.append("PR-D2 D-19: light theme must not exist in tokens.json or generated ThemeTokens.h")

cases = []
t = copy.deepcopy(tokens); t["color"]["dark"]["surface-9"] = {"$value": "#000000"}; cases.append(("unknown colour", t))
t = copy.deepcopy(tokens); del t["color"]["dark"]["accent"]; cases.append(("missing dark accent", t))
t = copy.deepcopy(tokens); t["color"]["light"] = copy.deepcopy(tokens["color"]["dark"]); cases.append(("forbidden light theme", t))
t = copy.deepcopy(tokens); t["shadow"] = {}; cases.append(("unknown group", t))
t = copy.deepcopy(tokens); del t["motion"]["fast"]; cases.append(("missing motion.fast", t))
t = copy.deepcopy(tokens); t["font"]["style"]["huge"] = {"size": 99, "line": 99, "weight": 400}; cases.append(("unknown style", t))
t = copy.deepcopy(tokens); t["elevation"]["2"]["$value"] = "soft"; cases.append(("bad shadow", t))
for name, case in cases:
    if run(case).returncode == 0:
        failures.append(f"{name}: generator accepted it")

for f in failures:
    print("FAIL", f)
print("gen_theme strictness:", "ok" if not failures else f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
