#!/bin/sh
# sp16-check-glibc [--allow-shared-plugin] FILE...
# BLD-03 hardening gate for SP-16 armel softfp binaries and .lv2/.clap plugins:
#   (a) Fails on any GLIBC_>2.13 symbol version.
#   (b) Fails on any dynamic GLIBCXX_* / CXXABI_* symbol or libstdc++.so / libgcc_s.so DT_NEEDED.
#   (c) Requires PT_INTERP == /lib/ld-linux.so.3 for dynamic executables (or no PT_INTERP for --allow-shared-plugin).
#   (d) Fails on armhf ABI flags (EF_ARM_ABI_FLOAT_HARD 0x400 / hard-float ABI / Tag_ABI_VFP_args: VFP registers).
#   (e) Fails on VFPv4 instructions (vfma/vfms/vfnma/vfnms) and forbidden plugin GUI/audio deps.
set -eu

allow_shared=0
while [ "$#" -gt 0 ]; do
  case "$1" in
    --allow-shared-plugin)
      allow_shared=1
      shift
      ;;
    --)
      shift
      break
      ;;
    -*)
      echo "usage: $0 [--allow-shared-plugin] FILE..." >&2
      exit 2
      ;;
    *)
      break
      ;;
  esac
done

if [ "$#" -eq 0 ]; then
  echo "usage: $0 [--allow-shared-plugin] FILE..." >&2
  exit 2
fi

READELF=${READELF:-arm-linux-gnueabi-readelf}
OBJDUMP=${OBJDUMP:-arm-linux-gnueabi-objdump}
status=0

for file in "$@"; do
  echo "== $file"
  if [ ! -f "$file" ]; then
    echo "error: file not found: $file" >&2
    status=1
    continue
  fi

  ehdr=$($READELF -h "$file" 2>/dev/null || true)
  elf_type=$(printf '%s\n' "$ehdr" | sed -n 's/^[[:space:]]*Type:[[:space:]]*\([^[:space:]]*\).*/\1/p')
  elf_flags=$(printf '%s\n' "$ehdr" | sed -n 's/^[[:space:]]*Flags:[[:space:]]*\(.*\)/\1/p')
  interp=$($READELF -l "$file" 2>/dev/null | sed -n 's/.*Requesting program interpreter: \(.*\)]/\1/p' | head -n 1)
  needed=$($READELF -d "$file" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' || true)
  has_dynamic=$($READELF -l "$file" 2>/dev/null | grep -E '^[[:space:]]*DYNAMIC[[:space:]]' || true)
  arm_attrs=$($READELF -A "$file" 2>/dev/null || true)

  if [ -n "$interp" ]; then
    echo "interpreter: $interp"
  fi
  if [ -n "$needed" ]; then
    printf '%s\n' "$needed" | sed 's/^/needs: /'
  fi

  # (c) PT_INTERP check
  if [ "$allow_shared" -eq 1 ]; then
    if [ "$elf_type" != "DYN" ]; then
      echo "ERROR: shared plugin must be ELF DYN (got: ${elf_type:-unknown})"
      status=1
    fi
    if [ -n "$interp" ]; then
      echo "ERROR: shared plugin must not carry PT_INTERP (got: $interp)"
      status=1
    fi
  else
    if [ -n "$has_dynamic" ] && [ "$interp" != "/lib/ld-linux.so.3" ]; then
      echo "ERROR: dynamic executable PT_INTERP must be /lib/ld-linux.so.3 (got: ${interp:-none})"
      status=1
    fi
  fi

  # (d) armhf ABI rejection (EF_ARM_ABI_FLOAT_HARD 0x400 + Tag_ABI_VFP_args: VFP registers)
  if printf '%s\n' "$elf_flags" | grep -qiE 'hard-float|0x[0-9a-f]*4[0-9a-f]{2}\b'; then
    echo "ERROR: armhf EF_ARM_ABI_FLOAT_HARD flag detected: $elf_flags"
    status=1
  fi
  if printf '%s\n' "$arm_attrs" | grep -qiE 'Tag_ABI_VFP_args:[[:space:]]*VFP registers'; then
    echo "ERROR: armhf Tag_ABI_VFP_args (VFP registers) detected; softfp required"
    status=1
  fi

  # (a) GLIBC_>2.13 symbol version check
  dynsyms=$($OBJDUMP -T "$file" 2>/dev/null || true)
  verneeds=$($READELF -V "$file" 2>/dev/null || true)
  too_new=$(printf '%s\n%s\n' "$dynsyms" "$verneeds" \
    | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sort -u \
    | python3 -c '
import sys
for line in sys.stdin:
    v = line.strip()[6:]
    parts = tuple(int(x) for x in v.split("."))
    if parts > (2, 13):
        print(line.strip())
')
  if [ -n "$too_new" ]; then
    echo "ERROR: GLIBC symbol version newer than 2.13:"
    printf '%s\n' "$too_new"
    status=1
  else
    echo "glibc symbol versions: ok (<= 2.13)"
  fi

  # (b) Dynamic GLIBCXX_* / CXXABI_* and dynamic libstdc++/libgcc rejection
  bad_cxx_syms=$(printf '%s\n' "$dynsyms" | grep -oE '(GLIBCXX|CXXABI)_[0-9A-Za-z_.]+' | sort -u || true)
  if [ -n "$bad_cxx_syms" ]; then
    echo "ERROR: dynamic C++ runtime symbols forbidden (must use -static-libstdc++ -Wl,--exclude-libs,ALL):"
    printf '%s\n' "$bad_cxx_syms"
    status=1
  fi
  bad_cxx_libs=$(printf '%s\n' "$needed" | grep -E '^(libstdc\+\+\.so|libgcc_s\.so)' || true)
  if [ -n "$bad_cxx_libs" ]; then
    echo "ERROR: dynamic libstdc++/libgcc DT_NEEDED forbidden:"
    printf '%s\n' "$bad_cxx_libs"
    status=1
  fi

  # (e) VFPv4 FMA instruction scan + forbidden plugin GUI/audio DT_NEEDED
  bad_vfma=$($OBJDUMP -d "$file" 2>/dev/null | grep -E '\bvf(n)?m[as]\.' | head -n 10 || true)
  if [ -n "$bad_vfma" ]; then
    echo "ERROR: VFPv4 FMA instruction detected (unsupported on Cortex-A9 VFPv3-D32):"
    printf '%s\n' "$bad_vfma"
    status=1
  fi
  if [ "$allow_shared" -eq 1 ] && [ -n "$needed" ]; then
    bad_plugin_deps=$(printf '%s\n' "$needed" | grep -E '^(libjack|libasound|libX11|libxcb|libgtk|libQt|libtk)' || true)
    if [ -n "$bad_plugin_deps" ]; then
      echo "ERROR: forbidden GUI/audio DT_NEEDED in headless plugin:"
      printf '%s\n' "$bad_plugin_deps"
      status=1
    fi
  fi
done

exit "$status"
