#!/usr/bin/env bash
# Native CI & local audit runner for SP16:LIVE (PR-E1A / ADR-TWL-07).
# Supports:
#   scripts/ci-audit.sh --lint
#   scripts/ci-audit.sh --armel-opt <build_dir>
#   scripts/ci-audit.sh --rt-audit <build_dir>
#   scripts/ci-audit.sh --clang-tidy <build_dir> [--keep-going] [--exclude-from <file>] [--exclude-db <compile_commands.json>] [--changed-only <base-ref>]
#   scripts/ci-audit.sh --all <build_dir> [--keep-going]
#   scripts/ci-audit.sh -h|--help
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd -P)"

usage() {
  cat <<'EOF'
Usage:
  scripts/ci-audit.sh --lint
  scripts/ci-audit.sh --armel-opt <build_dir>
  scripts/ci-audit.sh --rt-audit <build_dir>
  scripts/ci-audit.sh --clang-tidy <build_dir> [--keep-going] [--exclude-from <file>] [--exclude-db <compile_commands.json>] [--changed-only <base-ref>]
  scripts/ci-audit.sh --all <build_dir> [--keep-going]
  scripts/ci-audit.sh -h|--help
EOF
}

resolve_build_dir() {
  local raw="${1:-}"
  if [ -z "$raw" ] || [ ! -d "$raw" ]; then
    echo "ci-audit: build directory does not exist: $raw" >&2
    exit 2
  fi
  (cd "$raw" && pwd -P)
}

run_lint() {
  echo "== ci-audit: --lint =="
  python3 "$REPO_ROOT/tools/lint/check-deps.py"
  python3 "$REPO_ROOT/tools/lint/check-include-cycles.py"
  python3 "$REPO_ROOT/tools/lint/lint-specifics.py"
  python3 "$REPO_ROOT/tools/lint/rt-lint.py"
  python3 "$REPO_ROOT/tools/lint/lint-mvvm.py"
  python3 "$REPO_ROOT/tools/lint/check-docs-sync.py"
  python3 "$REPO_ROOT/tools/release/test_release_tools.py"
  local -a sh_files=()
  mapfile -t sh_files < <(find "$REPO_ROOT/scripts" "$REPO_ROOT/toolchain" -type f -name '*.sh' | LC_ALL=C sort)
  if [ "${#sh_files[@]}" -gt 0 ]; then
    local require_sc="${CI_AUDIT_REQUIRE_SHELLCHECK:-}"
    if [ -z "$require_sc" ]; then
      if [ "${CI:-}" = "true" ]; then
        require_sc="1"
      else
        require_sc="0"
      fi
    fi
    if command -v shellcheck >/dev/null 2>&1; then
      shellcheck -S warning "${sh_files[@]}"
    elif [ "$require_sc" = "1" ]; then
      echo "ci-audit: shellcheck required (CI=${CI:-unset}, CI_AUDIT_REQUIRE_SHELLCHECK=${CI_AUDIT_REQUIRE_SHELLCHECK:-unset}) but not found" >&2
      exit 1
    else
      echo "ci-audit: warning: shellcheck not found; skipping shellcheck -S warning" >&2
    fi
  fi
  echo "ci-audit: --lint PASS"
}

run_armel_opt() {
  local build_dir
  build_dir="$(resolve_build_dir "${1:-}")"
  local db="$build_dir/compile_commands.json"
  if [ ! -f "$db" ]; then
    echo "ci-audit: --armel-opt missing compile_commands.json in $build_dir" >&2
    exit 1
  fi
  echo "== ci-audit: --armel-opt =="
  python3 - "$db" "$REPO_ROOT" <<'PY'
import json
import pathlib
import re
import shlex
import sys

db_path = pathlib.Path(sys.argv[1])
repo_root = sys.argv[2].rstrip("/") + "/"
entries = json.loads(db_path.read_text(encoding="utf-8"))

def normalize_path(p: str) -> str:
    p = p.replace("\\", "/")
    if p.startswith(repo_root):
        return p[len(repo_root):]
    return p

src_entries = []
for entry in entries:
    fpath = entry.get("file", "").replace("\\", "/")
    if "/third_party/" in fpath or "/sdk/" in fpath or "/tests/" in fpath:
        continue
    if "/src/" in fpath or fpath.startswith("src/"):
        src_entries.append(entry)

if not src_entries:
    print("H-4 FAIL: no src/ compile_commands entries found", file=sys.stderr)
    sys.exit(1)

bad = []
for entry in src_entries:
    if "arguments" in entry and isinstance(entry["arguments"], list):
        tokens = [str(t) for t in entry["arguments"]]
    else:
        tokens = shlex.split(entry.get("command", ""))
    opts = [tok for tok in tokens if re.fullmatch(r"-O.*", tok)]
    last_opt = opts[-1] if opts else ""
    if last_opt not in ("-O2", "-O3"):
        bad.append((normalize_path(entry.get("file", "")), last_opt))

print(f"H-4 inspected {len(src_entries)} src/ translation units")
if bad:
    for path, opt in bad:
        print(f"H-4 FAIL: {path} effective optimization={opt!r}", file=sys.stderr)
    print(f"H-4 FAIL: {len(bad)} unit(s) missing effective -O2/-O3", file=sys.stderr)
    sys.exit(1)
print(f"H-4 PASS: all {len(src_entries)} src/ units compile with -O2 or -O3")
PY
}

run_rt_audit() {
  local build_dir
  build_dir="$(resolve_build_dir "${1:-}")"
  echo "== ci-audit: --rt-audit =="
  python3 - "$build_dir" "$REPO_ROOT" <<'PY'
import os
import pathlib
import re
import shutil
import subprocess
import sys

build_dir = pathlib.Path(sys.argv[1])
repo_root = sys.argv[2].rstrip("/") + "/"
cache_file = build_dir / "CMakeCache.txt"

def rel_path(p: pathlib.Path | str) -> str:
    s = str(p).replace("\\", "/")
    bd = str(build_dir).rstrip("/") + "/"
    if s.startswith(repo_root):
        return s[len(repo_root):]
    if s.startswith(bd):
        return "<build>/" + s[len(bd):]
    return s

cache_vars: dict[str, str] = {}
if cache_file.is_file():
    for line in cache_file.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")):
            continue
        m = re.match(r"^([^:=]+):[^=]*=(.*)$", line)
        if m:
            cache_vars[m.group(1).strip()] = m.group(2).strip()

if cache_vars.get("APP_SANITIZERS", "").upper() in ("ON", "TRUE", "1", "YES"):
    print("rt-audit ERROR: refusing ASan-instrumented build (APP_SANITIZERS=ON in CMakeCache.txt)", file=sys.stderr)
    sys.exit(1)

def find_tool(names: list[str]) -> str | None:
    extra_dirs = ["/opt/sp16/toolchain/bin"]
    path_env = os.environ.get("PATH", "")
    search_path = os.pathsep.join([path_env, *extra_dirs]) if path_env else os.pathsep.join(extra_dirs)
    for name in names:
        found = shutil.which(name, path=search_path)
        if found:
            return found
    return None

livesp16_exe = build_dir / "src" / "app" / "livesp16"
src_build = build_dir / "src"
sample_objs = sorted(src_build.rglob("*.cpp.o")) if src_build.is_dir() else []

is_arm = False
platform_val = cache_vars.get("APP_PLATFORM", "").lower()
proc_val = cache_vars.get("CMAKE_SYSTEM_PROCESSOR", "").lower()
cc_val = cache_vars.get("CMAKE_C_COMPILER", "").lower()
tc_val = cache_vars.get("CMAKE_TOOLCHAIN_FILE", "").lower()
if (
    platform_val == "imx6"
    or "arm" in proc_val
    or "arm-linux-gnueabi" in cc_val
    or "cross.cmake" in tc_val
    or "armel" in str(build_dir).lower()
):
    is_arm = True
else:
    probe_target = livesp16_exe if livesp16_exe.is_file() else (sample_objs[0] if sample_objs else None)
    if probe_target is not None:
        probe_readelf = find_tool(["arm-linux-gnueabi-readelf", "readelf"])
        if probe_readelf:
            hdr = subprocess.run([probe_readelf, "-h", "--", str(probe_target)], capture_output=True, text=True, check=False)
            if re.search(r"Machine:\s+ARM\b", hdr.stdout):
                is_arm = True

if is_arm:
    nm_bin = find_tool(["arm-linux-gnueabi-nm", "nm"])
    gcc_nm_bin = find_tool(["arm-linux-gnueabi-gcc-nm", "arm-linux-gnueabi-nm", "gcc-nm", "nm"])
    readelf_bin = find_tool(["arm-linux-gnueabi-readelf", "readelf"])
    objdump_bin = find_tool(["arm-linux-gnueabi-objdump", "objdump"])
else:
    nm_bin = find_tool(["nm"])
    gcc_nm_bin = find_tool(["gcc-nm", "nm"])
    readelf_bin = find_tool(["readelf"])
    objdump_bin = find_tool(["objdump"])

for label, tool in (("nm", nm_bin), ("readelf", readelf_bin), ("objdump", objdump_bin)):
    if not tool:
        print(f"rt-audit ERROR: required binutils tool not found: {label}", file=sys.stderr)
        sys.exit(1)

def run_cmd(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, capture_output=True, text=True, errors="replace", check=False)

# Detect ASan symbols even if CMakeCache.txt was absent or modified.
if not src_build.is_dir():
    print(f"rt-audit ERROR: missing src build output directory: {rel_path(src_build)}", file=sys.stderr)
    sys.exit(1)

if livesp16_exe.is_file():
    nm_exe = run_cmd([nm_bin, "-u", "--", str(livesp16_exe)])
    if re.search(r"\b__asan_(?:init|report_)", nm_exe.stdout):
        print("rt-audit ERROR: refusing ASan-instrumented executable (__asan_ symbols present)", file=sys.stderr)
        sys.exit(1)
elif sample_objs:
    nm_probe = run_cmd([nm_bin, "-u", "--", str(sample_objs[0])])
    if re.search(r"\b__asan_(?:init|report_)", nm_probe.stdout):
        print("rt-audit ERROR: refusing ASan-instrumented object build (__asan_ symbols present)", file=sys.stderr)
        sys.exit(1)

# Detect Slim-LTO mode.
is_lto = False
if sample_objs:
    sec_res = run_cmd([readelf_bin, "-S", "--", str(sample_objs[0])])
    if ".gnu.lto_" in sec_res.stdout:
        is_lto = True
elif cache_vars.get("APP_LTO", "").upper() in ("ON", "TRUE", "1", "YES") and platform_val == "imx6":
    is_lto = True

print(f"rt-audit mode: {'Slim-LTO' if is_lto else 'non-LTO'} (arch={'arm' if is_arm else 'host'})")

FORBIDDEN_EXACT = {
    "malloc", "calloc", "realloc", "free", "posix_memalign", "aligned_alloc",
    "__cxa_throw", "__cxa_rethrow", "__cxa_allocate_exception", "__cxa_guard_acquire",
    "pthread_mutex_lock", "pthread_mutex_trylock", "pthread_rwlock_rdlock", "pthread_rwlock_wrlock",
    "printf", "fprintf", "vprintf", "vfprintf", "puts", "fputs", "perror",
    "fopen", "fwrite", "fread", "fclose",
}
FORBIDDEN_PREFIXES = (
    "operator new", "operator delete", "std::__throw_",
    "std::mutex::", "std::recursive_mutex::", "std::shared_mutex::",
    "std::condition_variable::", "std::cout", "std::cerr", "std::clog",
    "gui::", "surface::", "viewmodel::", "freesp16", "deck::",
)
UI_LEAK_RE = re.compile(
    r"(gui::|surface::|viewmodel::|freesp16|deck::"
    r"|\b(?:XOpenDisplay|XCloseDisplay|XCreateWindow|XDestroyWindow|XPutImage|XNextEvent|XPending|libX11|libXext|libXi)\b"
    r"|\b(?:wl_display_\w+|wl_surface_\w+|wl_registry_\w+|wl_compositor_\w+|libwayland\w*)\b"
    r"|\b(?:eglGetDisplay|eglInitialize|eglCreateContext|eglCreateWindowSurface|eglSwapBuffers|eglMakeCurrent|libEGL)\b"
    r"|\b(?:glClear|glDrawArrays|glDrawElements|glCreateProgram|glShaderSource|glBindFramebuffer|libGLES\w*)\b)"
)

def check_forbidden_sym(sym: str) -> str | None:
    sym_clean = re.sub(r"(?:@plt|@GLIBC_\S+|[+-]0x[0-9a-fA-F]+)$", "", sym).strip()
    base = sym_clean.split("(")[0].strip()
    if base in FORBIDDEN_EXACT:
        return base
    for p in FORBIDDEN_PREFIXES:
        if sym_clean.startswith(p) or base.startswith(p):
            return p
    return None

def fn_namespace_buckets(fn: str) -> list[str]:
    qual = fn.split("(")[0].strip()
    matched = []
    for bucket in ("engine::", "dsp::", "fx::", "plugin::", "audio::"):
        if not re.search(r"(?:^|\s)" + re.escape(bucket), qual):
            continue
        if bucket == "plugin::" and not any(k in qual for k in ("InstanceProcess", "Events", "PluginEffect", "PluginInstrument")):
            continue
        tail = qual.split("::")[-1]
        if "~" in tail:
            continue
        if re.match(r"^(?:process|step|render|apply|retire|adopt|takeReleased|activate|stop|retrigger|silenceAndClear)", tail):
            matched.append(bucket)
    return matched

violations: list[str] = []
bucket_counts: dict[str, set[str]] = {"engine::": set(), "dsp::": set(), "fx::": set(), "plugin::": set(), "audio::": set()}

# 1. Audit RT entrypoints across all 4 buckets.
if is_lto:
    if not livesp16_exe.is_file():
        violations.append(f"[LTO] Missing linked binary for Slim-LTO audit: {rel_path(livesp16_exe)}")
    else:
        dis = run_cmd([objdump_bin, "-dC", "--", str(livesp16_exe)])
        if dis.returncode != 0:
            violations.append(f"[LTO] objdump failed on {rel_path(livesp16_exe)}: {dis.stderr.strip()}")
        cur_fn = ""
        cur_buckets: list[str] = []
        for line in dis.stdout.splitlines():
            m = re.match(r"^[0-9a-f]+\s+<(.+)>:\s*$", line)
            if m:
                cur_fn = m.group(1)
                cur_buckets = fn_namespace_buckets(cur_fn)
                for b in cur_buckets:
                    bucket_counts[b].add(cur_fn)
                continue
            if cur_buckets:
                cm = re.search(r"<(.+)>\s*$", line)
                if cm:
                    target = cm.group(1)
                    bad = check_forbidden_sym(target)
                    if bad:
                        violations.append(f"[RT-LTO:{cur_buckets[0]}] {cur_fn} -> forbidden call '{target}' (matched '{bad}')")
else:
    rt_objs: list[pathlib.Path] = []
    for mod in ("dsp", "fx", "engine", "plugin", "audio"):
        mod_dir = src_build / mod
        if mod_dir.is_dir():
            rt_objs.extend(sorted(mod_dir.rglob("*.o")))
    if not rt_objs:
        violations.append(f"[RT-OBJ] No compiled .o objects found under {rel_path(src_build)}")
    for obj in rt_objs:
        dis = run_cmd([objdump_bin, "-drC", "--", str(obj)])
        if dis.returncode != 0:
            violations.append(f"[RT-OBJ] objdump failed on {rel_path(obj)}: {dis.stderr.strip()}")
            continue
        cur_fn = ""
        cur_buckets = []
        for line in dis.stdout.splitlines():
            m = re.match(r"^[0-9a-f]+\s+<(.+)>:\s*$", line)
            if m:
                cur_fn = m.group(1)
                cur_buckets = fn_namespace_buckets(cur_fn)
                for b in cur_buckets:
                    bucket_counts[b].add(cur_fn)
                continue
            if cur_buckets:
                rm = re.search(r"\bR_(?:X86_64|ARM|AARCH64)_\S+\s+(.+?)\s*$", line)
                if rm:
                    target = rm.group(1)
                    bad = check_forbidden_sym(target)
                    if bad:
                        violations.append(
                            f"[RT-OBJ:{cur_buckets[0]}] {rel_path(obj)} :: {cur_fn} -> forbidden reloc '{target}' (matched '{bad}')"
                        )

for b, fns in bucket_counts.items():
    print(f"  bucket {b}: {len(fns)} RT function(s) audited")
    if len(fns) == 0:
        violations.append(f"[RT-COVERAGE] Bucket '{b}' matched 0 RT functions (check build targets or symbol patterns)")

# 2. Audit the 4 pure DSP kernel TUs.
PURE_DSP_TUS = ("Filters.cpp.o", "Oscillator.cpp.o", "Ramps.cpp.o", "StretchKernels.cpp.o")
dsp_dir = src_build / "dsp"
lib_dsp = dsp_dir / "libapp_dsp.a"

if is_lto:
    if not lib_dsp.is_file():
        violations.append(f"[PURE-DSP] Missing {rel_path(lib_dsp)}")
    else:
        nm_dsp = run_cmd([gcc_nm_bin, "-C", "--", str(lib_dsp)])
        cur_member = ""
        seen_members: set[str] = set()
        for line in nm_dsp.stdout.splitlines():
            if line.endswith(":") and not line.startswith(" "):
                cur_member = line[:-1].strip()
                if cur_member in PURE_DSP_TUS:
                    seen_members.add(cur_member)
                continue
            if cur_member in PURE_DSP_TUS:
                sym = re.sub(r"^[0-9a-fA-F\s]*[A-Za-z?]\s+", "", line).strip()
                bad = check_forbidden_sym(sym)
                if bad:
                    violations.append(f"[PURE-DSP] {cur_member} references forbidden symbol '{sym}' (matched '{bad}')")
                ui_m = UI_LEAK_RE.search(sym)
                if ui_m:
                    violations.append(f"[PURE-DSP] {cur_member} references UI/OS symbol '{sym}'")
        for tu in PURE_DSP_TUS:
            if tu not in seen_members:
                violations.append(f"[PURE-DSP] Missing pure DSP member '{tu}' in {rel_path(lib_dsp)}")
else:
    for tu in PURE_DSP_TUS:
        matches = sorted(dsp_dir.rglob(tu)) if dsp_dir.is_dir() else []
        if not matches:
            violations.append(f"[PURE-DSP] Missing pure DSP object '{tu}' under {rel_path(dsp_dir)}")
            continue
        for obj in matches:
            nm_tu = run_cmd([nm_bin, "-uC", "--", str(obj)])
            for line in nm_tu.stdout.splitlines():
                sym = re.sub(r"^\s*U\s+", "", line).strip()
                bad = check_forbidden_sym(sym)
                if bad:
                    violations.append(f"[PURE-DSP] {rel_path(obj)} undefined symbol '{sym}' (matched '{bad}')")
                if UI_LEAK_RE.search(sym):
                    violations.append(f"[PURE-DSP] {rel_path(obj)} UI/OS symbol '{sym}'")

print(f"  pure DSP TUs checked: {', '.join(PURE_DSP_TUS)}")

# 3. Audit the 6 UI-isolated RT static libraries.
UI_ISOLATED_LIBS = ("dsp", "fx", "engine", "midi", "sync", "audio")
for mod in UI_ISOLATED_LIBS:
    lib_path = src_build / mod / f"libapp_{mod}.a"
    if not lib_path.is_file():
        violations.append(f"[UI-ISOLATION] Missing static library: {rel_path(lib_path)}")
        continue
    nm_tool = gcc_nm_bin if is_lto else nm_bin
    nm_res = run_cmd([nm_tool, "-C", "--", str(lib_path)])
    if nm_res.returncode != 0:
        violations.append(f"[UI-ISOLATION] {nm_tool} failed on {rel_path(lib_path)}: {nm_res.stderr.strip()}")
        continue
    lines = nm_res.stdout.splitlines()
    if not lines:
        violations.append(f"[UI-ISOLATION] Empty symbol table for {rel_path(lib_path)}")
        continue
    for line in lines:
        if UI_LEAK_RE.search(line):
            violations.append(f"[UI-ISOLATION] {rel_path(lib_path)} forbidden symbol: {line.strip()}")

print(f"  UI-isolated RT libs checked: {', '.join('app_' + m for m in UI_ISOLATED_LIBS)}")

# 4. Check legacy symbol leakage on livesp16 / base / plugin if present.
for extra_lib in (src_build / "base" / "libapp_base.a", src_build / "plugin" / "libapp_plugin.a", livesp16_exe):
    if not extra_lib.is_file():
        continue
    nm_tool = gcc_nm_bin if (is_lto and extra_lib.suffix == ".a") else nm_bin
    nm_res = run_cmd([nm_tool, "-C", "--", str(extra_lib)])
    for line in nm_res.stdout.splitlines():
        if "freesp16" in line or "deck::" in line:
            violations.append(f"[LEGACY-SYMBOL] {rel_path(extra_lib)} symbol leakage: {line.strip()}")

if violations:
    print(f"\nrt-audit: {len(violations)} finding(s) detected:", file=sys.stderr)
    for item in violations:
        print(f"  - {item}", file=sys.stderr)
    sys.exit(1)

print("ci-audit: --rt-audit PASS (0 violations)")
PY
}

run_clang_tidy() {
  local build_dir
  build_dir="$(resolve_build_dir "${1:-}")"
  shift
  local keep_going=0
  local changed_only_ref=""
  local -a py_flags=()
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --keep-going)
        keep_going=1
        shift
        ;;
      --exclude-from)
        if [ "$#" -lt 2 ] || [ -z "$2" ]; then
          echo "ci-audit: --exclude-from requires a file path" >&2
          usage >&2
          exit 2
        fi
        if [ ! -f "$2" ] || [ ! -r "$2" ]; then
          echo "ci-audit: --exclude-from file missing or unreadable: $2" >&2
          exit 2
        fi
        py_flags+=("--exclude-from" "$2")
        shift 2
        ;;
      --exclude-db)
        if [ "$#" -lt 2 ] || [ -z "$2" ]; then
          echo "ci-audit: --exclude-db requires a compile_commands.json path" >&2
          usage >&2
          exit 2
        fi
        if [ ! -f "$2" ] || [ ! -r "$2" ]; then
          echo "ci-audit: --exclude-db file missing or unreadable: $2" >&2
          exit 2
        fi
        py_flags+=("--exclude-db" "$2")
        shift 2
        ;;
      --changed-only)
        if [ "$#" -lt 2 ] || [ -z "$2" ]; then
          echo "ci-audit: --changed-only requires a base git ref" >&2
          usage >&2
          exit 2
        fi
        changed_only_ref="$2"
        py_flags+=("--changed-only" "$2")
        shift 2
        ;;
      *)
        echo "ci-audit: unknown --clang-tidy option '$1'" >&2
        usage >&2
        exit 2
        ;;
    esac
  done
  local db="$build_dir/compile_commands.json"
  if [ ! -f "$db" ]; then
    echo "ci-audit: --clang-tidy missing compile_commands.json in $build_dir" >&2
    exit 1
  fi
  if ! command -v clang-tidy >/dev/null 2>&1; then
    echo "ci-audit: clang-tidy not found in PATH" >&2
    exit 1
  fi
  echo "== ci-audit: --clang-tidy (keep-going=$keep_going, changed-only=${changed_only_ref:-none}) =="
  python3 - "$db" "$build_dir" "$REPO_ROOT" "$keep_going" ${py_flags[@]+"${py_flags[@]}"} <<'PY'
import concurrent.futures
import json
import os
import pathlib
import subprocess
import sys

db_path = pathlib.Path(sys.argv[1])
build_dir = sys.argv[2]
repo_root = sys.argv[3].rstrip("/")
keep_going = sys.argv[4] == "1"

exclude_files: list[str] = []
exclude_dbs: list[str] = []
changed_only_ref: str | None = None
idx = 5
while idx < len(sys.argv):
    flag = sys.argv[idx]
    if flag == "--exclude-from" and idx + 1 < len(sys.argv):
        exclude_files.append(sys.argv[idx + 1])
        idx += 2
    elif flag == "--exclude-db" and idx + 1 < len(sys.argv):
        exclude_dbs.append(sys.argv[idx + 1])
        idx += 2
    elif flag == "--changed-only" and idx + 1 < len(sys.argv):
        changed_only_ref = sys.argv[idx + 1]
        idx += 2
    else:
        print(f"clang-tidy ERROR: unexpected option {flag!r}", file=sys.stderr)
        sys.exit(2)

def extract_src_tus(compile_db: pathlib.Path) -> list[str]:
    entries = json.loads(compile_db.read_text(encoding="utf-8"))
    seen: set[str] = set()
    result: list[str] = []
    repo_path = pathlib.Path(repo_root)
    for entry in entries:
        raw = str(entry.get("file", "")).replace("\\", "/")
        if not raw:
            continue
        try:
            candidate = pathlib.Path(raw)
            if not candidate.is_absolute():
                candidate = repo_path / raw
            resolved = str(candidate.resolve()).replace("\\", "/")
        except OSError:
            resolved = raw
        if not resolved.startswith(repo_root + "/src/"):
            continue
        if not resolved.endswith((".c", ".cpp", ".cc", ".cxx")):
            continue
        if resolved not in seen:
            seen.add(resolved)
            result.append(resolved)
    return result

CONFIG_SENTINELS = (
    ".clang-tidy",
    "src/dsp/.clang-tidy",
    "src/engine/.clang-tidy",
    "src/fx/.clang-tidy",
    "src/midi/.clang-tidy",
    "CMakeLists.txt",
    ".github/workflows/ci.yml",
    ".github/clang-tidy-wave2-excludes.txt",
)
SRC_TU_SUFFIXES = (".c", ".cc", ".cpp", ".cxx")
SRC_HEADER_SUFFIXES = (".h", ".hpp", ".def", ".inl")

def normalize_rel(raw: str) -> str:
    rel = raw.replace("\\", "/").strip()
    while rel.startswith("./"):
        rel = rel[2:]
    return rel.lstrip("/")

def git_changed_files(base_ref: str) -> list[str] | None:
    for diff_args in ([f"{base_ref}...HEAD"], [base_ref, "HEAD"]):
        res = subprocess.run(
            ["git", "diff", "--name-only", "--diff-filter=ACMR", *diff_args],
            cwd=repo_root,
            capture_output=True,
            text=True,
            errors="replace",
            check=False,
        )
        if res.returncode == 0:
            return [line.strip() for line in res.stdout.splitlines() if line.strip()]
    return None

def filter_changed_tus(tus: list[str], changed_files: list[str]) -> tuple[list[str], str | None]:
    changed = {normalize_rel(path) for path in changed_files}
    if changed.intersection(CONFIG_SENTINELS):
        return tus, "global config change"

    direct_tus: set[str] = set()
    modules: set[str] = set()
    for rel in changed:
        if not rel.startswith("src/"):
            continue
        if rel.endswith(SRC_TU_SUFFIXES):
            direct_tus.add(rel)
        elif rel.endswith(SRC_HEADER_SUFFIXES):
            rest = rel[len("src/"):]
            if "/" not in rest:
                continue
            module = rest.split("/", 1)[0]
            if module == "base":
                return tus, "src/base/ header change"
            modules.add(module)

    if not direct_tus and not modules:
        return [], None

    repo_prefix = repo_root + "/"
    selected: list[str] = []
    for tu in tus:
        rel = tu[len(repo_prefix):] if tu.startswith(repo_prefix) else tu
        if rel in direct_tus or any(rel.startswith(f"src/{module}/") for module in modules):
            selected.append(tu)
    return selected, None

tus = extract_src_tus(db_path)

if not tus:
    print("clang-tidy ERROR: no src/ translation units found in compile_commands.json", file=sys.stderr)
    sys.exit(1)

exclude_prefixes: list[str] = []
for ef in exclude_files:
    ef_path = pathlib.Path(ef)
    try:
        raw_text = ef_path.read_text(encoding="utf-8")
    except OSError as exc:
        print(f"clang-tidy ERROR: unable to read --exclude-from {ef}: {exc}", file=sys.stderr)
        sys.exit(2)
    for raw_line in raw_text.splitlines():
        line = raw_line.strip().replace("\\", "/")
        if not line or line.startswith("#"):
            continue
        while line.startswith("./"):
            line = line[2:]
        line = line.lstrip("/")
        if line:
            exclude_prefixes.append(line)

excluded_count = 0
if exclude_prefixes:
    prefix_tuple = tuple(exclude_prefixes)
    filtered_tus: list[str] = []
    repo_prefix_len = len(repo_root) + 1
    for tu in tus:
        rel_tu = tu[repo_prefix_len:]
        if rel_tu.startswith(prefix_tuple):
            excluded_count += 1
        else:
            filtered_tus.append(tu)
    tus = filtered_tus
    if not tus:
        print("clang-tidy ERROR: no src/ translation units left after --exclude-from filtering", file=sys.stderr)
        sys.exit(1)

skipped_db = 0
if exclude_dbs:
    covered_tus: set[str] = set()
    for edb in exclude_dbs:
        edb_path = pathlib.Path(edb)
        if not edb_path.is_file():
            print(f"clang-tidy ERROR: --exclude-db file does not exist: {edb}", file=sys.stderr)
            sys.exit(2)
        covered_tus.update(extract_src_tus(edb_path))
    remaining_tus: list[str] = []
    for tu in tus:
        if tu in covered_tus:
            skipped_db += 1
        else:
            remaining_tus.append(tu)
    tus = remaining_tus

jobs = max(1, os.cpu_count() or 1)
notes: list[str] = []
if exclude_files:
    notes.append(f"excluded {excluded_count} via --exclude-from")
if exclude_dbs:
    notes.append(f"skipped {skipped_db} already in --exclude-db")
if changed_only_ref is not None:
    changed_files = git_changed_files(changed_only_ref)
    if changed_files is None:
        notes.append(f"{changed_only_ref}: unresolved base ref, full sweep")
    else:
        tus, full_reason = filter_changed_tus(tus, changed_files)
        if full_reason is not None:
            notes.append(f"{changed_only_ref}: full sweep ({full_reason})")
        elif not tus:
            print("ci-audit: --clang-tidy PASS (0 changed TUs)")
            sys.exit(0)
        else:
            notes.append(f"{changed_only_ref}: {len(tus)} changed TU(s)")
suffix = f" ({', '.join(notes)})" if notes else ""
print(f"clang-tidy: auditing {len(tus)} src/ translation unit(s) with {jobs} worker(s){suffix}")

if not tus:
    print(f"ci-audit: --clang-tidy PASS (0/0 clean{suffix})")
    sys.exit(0)

def normalize_output(text: str) -> str:
    return text.replace(repo_root + "/", "")

def run_one(tu: str) -> tuple[str, int, str]:
    res = subprocess.run(
        ["clang-tidy", "--quiet", "-p", build_dir, tu],
        cwd=repo_root,
        capture_output=True,
        text=True,
        errors="replace",
        check=False,
    )
    combined = "\n".join(part for part in (res.stdout.strip(), res.stderr.strip()) if part)
    return tu, res.returncode, normalize_output(combined)

failures: list[tuple[str, int, str]] = []
with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
    future_map = {pool.submit(run_one, tu): tu for tu in tus}
    for fut in concurrent.futures.as_completed(future_map):
        tu, rc, out = fut.result()
        if rc != 0:
            failures.append((tu, rc, out))
            if not keep_going:
                for pending in future_map:
                    pending.cancel()
                print(f"clang-tidy FAIL on {normalize_output(tu)} (rc={rc}):", file=sys.stderr)
                if out:
                    print(out, file=sys.stderr)
                sys.exit(1)

if failures:
    failures.sort(key=lambda item: item[0])
    print(f"clang-tidy summary: {len(failures)}/{len(tus)} file(s) with findings", file=sys.stderr)
    for tu, rc, out in failures:
        print(f"\n--- {normalize_output(tu)} (rc={rc}) ---", file=sys.stderr)
        if out:
            print(out, file=sys.stderr)
    sys.exit(1)

print(f"ci-audit: --clang-tidy PASS ({len(tus)}/{len(tus)} clean)")
PY
}

if [ "$#" -lt 1 ]; then
  usage >&2
  exit 2
fi

mode="$1"
shift

case "$mode" in
  -h|--help)
    if [ "$#" -ne 0 ]; then
      usage >&2
      exit 2
    fi
    usage
    exit 0
    ;;
  --lint)
    if [ "$#" -ne 0 ]; then
      usage >&2
      exit 2
    fi
    run_lint
    ;;
  --armel-opt)
    if [ "$#" -ne 1 ]; then
      usage >&2
      exit 2
    fi
    run_armel_opt "$1"
    ;;
  --rt-audit)
    if [ "$#" -ne 1 ]; then
      usage >&2
      exit 2
    fi
    run_rt_audit "$1"
    ;;
  --clang-tidy)
    if [ "$#" -lt 1 ]; then
      usage >&2
      exit 2
    fi
    run_clang_tidy "$@"
    ;;
  --all)
    if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
      usage >&2
      exit 2
    fi
    all_tidy_flag=()
    if [ "$#" -eq 2 ]; then
      if [ "$2" = "--keep-going" ]; then
        all_tidy_flag=("--keep-going")
      else
        usage >&2
        exit 2
      fi
    fi
    bdir="$(resolve_build_dir "$1")"
    run_lint
    run_rt_audit "$bdir"
    if [ -f "$bdir/CMakeCache.txt" ] \
      && grep -q "^APP_PLATFORM:STRING=imx6$" "$bdir/CMakeCache.txt" \
      && grep -qi "^CMAKE_BUILD_TYPE:STRING=Release$" "$bdir/CMakeCache.txt"; then
      run_armel_opt "$bdir"
    fi
    run_clang_tidy "$bdir" ${all_tidy_flag[@]+"${all_tidy_flag[@]}"}
    ;;
  *)
    echo "ci-audit: unknown option '$mode'" >&2
    usage >&2
    exit 2
    ;;
esac
