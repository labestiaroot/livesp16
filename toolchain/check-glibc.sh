#!/bin/sh
# sp16-check-glibc FILE...
# Fails if an ARM binary needs a glibc symbol version newer than 2.13 (the SP-16's C library),
# and prints the interpreter and the needed shared libraries.
set -eu
if [ "$#" -eq 0 ]; then
  echo "Usage: $0 FILE..." >&2
  exit 1
fi
status=0
for file in "$@"; do
  if [ ! -f "$file" ] || [ ! -r "$file" ]; then
    echo "Error: file not found or not readable: $file" >&2
    status=1
    continue
  fi
  echo "== $file"
  arm-linux-gnueabi-readelf -l "$file" | sed -n 's/.*Requesting program interpreter: \(.*\)]/interpreter: \1/p'
  arm-linux-gnueabi-readelf -d "$file" | sed -n 's/.*Shared library: \[\(.*\)\]/needs: \1/p'
  if ! objdump_out=$(arm-linux-gnueabi-objdump -T "$file"); then
    echo "Error: arm-linux-gnueabi-objdump failed for: $file" >&2
    status=1
    continue
  fi
  too_new=$(printf '%s\n' "$objdump_out" \
    | grep -o 'GLIBC_[0-9][0-9.]*' | sort -u \
    | python3 -c '
import sys
for line in sys.stdin:
    v = line.strip()[6:]
    if tuple(int(x) for x in v.split(".")) > (2, 13):
        print(line.strip())')
  if [ -n "$too_new" ]; then
    echo "TOO NEW for glibc 2.13:"; echo "$too_new"; status=1
  else
    echo "glibc symbol versions: ok (<= 2.13)"
  fi
done
exit $status
