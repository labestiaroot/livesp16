#!/bin/sh
# sdk/sp16-clap/check-plugin.sh PLUGIN.clap [--unit]
# The checks the host's scanner makes before it probes a plug-in (src/plugin/clap/ElfCheck): an ELF shared object
# for the host's architecture that exports clap_entry; with --unit also the SP-16's ABI: 32-bit ARM, soft-float calls
# (armel), no glibc symbol newer than 2.13, no libstdc++ / libgcc_s dependency, and clap_entry as the only export.
set -eu
if [ "$#" -lt 1 ] || [ -z "${1:-}" ]; then
  echo "usage: $0 PLUGIN.clap [--unit]" >&2
  exit 2
fi
file=$1
unit=${2:-}
readelf=${READELF:-readelf}
[ "$unit" = "--unit" ] && command -v arm-linux-gnueabi-readelf >/dev/null && readelf=arm-linux-gnueabi-readelf
status=0
fail() { echo "FAIL: $*"; status=1; }
"$readelf" -h "$file" >/dev/null 2>&1 || { echo "FAIL: not an ELF file"; exit 1; }
"$readelf" -h "$file" | grep -q 'DYN' || fail "not a shared object"
exports=$("$readelf" --dyn-syms -W "$file" | awk '$1 ~ /^[0-9]+:$/ && $5 != "LOCAL" && $7 != "UND" && $8 != "" && $4 != "SECTION" && $4 != "FILE" {print $8}' | sed 's/@.*//' | sort -u)
echo "$exports" | grep -qx clap_entry || fail "clap_entry is not exported"
if [ "$unit" = "--unit" ]; then
  "$readelf" -h "$file" | grep -q 'ELF32' || fail "not 32-bit"
  "$readelf" -h "$file" | grep -q 'ARM' || fail "not ARM"
  "$readelf" -h "$file" | grep -q 'hard-float' && fail "hard-float ABI (the unit is armel softfp)"
  others=$(echo "$exports" | grep -vx clap_entry || true)
  [ -z "$others" ] || fail "exports more than clap_entry: $(printf '%s' "$others" | tr '\n' ' ')"
  "$readelf" -d "$file" | grep -Eq 'libstdc\+\+|libgcc_s' && fail "links the C++ runtime dynamically (use -static-libstdc++ -static-libgcc)"
  too_new=$("$readelf" -V -W "$file" | grep -o 'GLIBC_[0-9][0-9.]*' | sort -u | awk -F'[_.]' '($2 + 0) > 2 || (($2 + 0) == 2 && ($3 + 0) > 13) || (($2 + 0) == 2 && ($3 + 0) == 13 && ($4 + 0) > 0)')
  [ -z "$too_new" ] || fail "needs glibc symbols newer than 2.13: $(printf '%s' "$too_new" | tr '\n' ' ')"
fi
[ $status -eq 0 ] && echo "ok: $file"
exit $status
