#!/bin/sh
# Cross-build headless armel softfp LV2/CLAP plugins inside the SP-16 toolchain container
# (sp16-toolchain:gcc11-egl) using toolchain/lv2-cross/lv2-cross.cmake and recipes.json.
#
# Usage:
#   scripts/build-lv2-armel.sh --list
#   scripts/build-lv2-armel.sh --verify-env
#   scripts/build-lv2-armel.sh <recipe|all>
#
# Optional env overrides:
#   TOOLCHAIN_IMAGE   Docker image tag (default: sp16-toolchain:gcc11-egl)
#   LV2_SRC_ROOT      Directory containing upstream plugin source checkouts (default: third_party/lv2-plugins)
#   LV2_OUT_DIR       Output directory for verified .lv2/.clap artifacts (default: out/armel/plugins)
#   JOBS              Parallel build jobs inside container
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
cd "$REPO_ROOT"

IMAGE=${TOOLCHAIN_IMAGE:-sp16-toolchain:gcc11-egl}
RECIPES_FILE=toolchain/lv2-cross/recipes.json
TOOLCHAIN_CMAKE=toolchain/lv2-cross/lv2-cross.cmake
CHECK_GLIBC=toolchain/check-glibc.sh
SRC_ROOT=${LV2_SRC_ROOT:-third_party/lv2-plugins}
OUT_DIR=${LV2_OUT_DIR:-out/armel/plugins}

usage() {
  echo "usage: $0 [--list | --verify-env | <recipe|all>]" >&2
}

list_recipes() {
  python3 - "$RECIPES_FILE" <<'PYEOF'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    data = json.load(fh)

for r in data.get("recipes", []):
    print(
        f"{r['id']:18s} format={r['format']:4s} build={r['buildSystem']:8s} "
        f"tier={r['cpuTier']} rack64={str(r['allowInRack64']).lower()}"
    )
PYEOF
}

verify_env() {
  for req in "$RECIPES_FILE" "$TOOLCHAIN_CMAKE" "$CHECK_GLIBC"; do
    if [ ! -f "$req" ]; then
      echo "error: missing required file: $req" >&2
      exit 1
    fi
  done

  python3 - "$RECIPES_FILE" <<'PYEOF'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    data = json.load(fh)

recipes = data.get("recipes", [])
if not recipes:
    raise SystemExit("recipes.json contains no recipes")
for r in recipes:
    for key in ("id", "format", "buildSystem", "cpuTier", "allowInRack64"):
        if key not in r:
            raise SystemExit(f"recipe missing required field: {key}")
print(f"recipes.json: ok ({len(recipes)} recipes)")
PYEOF

  sh -n "$CHECK_GLIBC"
  echo "check-glibc.sh: syntax ok"

  if [ "${DRY_RUN:-0}" = "1" ]; then
    echo "verify-env: DRY_RUN=1 (skipping docker daemon inspection)"
    return 0
  fi

  if ! command -v docker >/dev/null 2>&1; then
    echo "error: docker is not installed or not in PATH" >&2
    exit 1
  fi
  if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    echo "error: toolchain docker image not found: $IMAGE (build with: docker build -t $IMAGE toolchain)" >&2
    exit 1
  fi

  docker run --rm -v "$REPO_ROOT:/work" -w /work "$IMAGE" sh -c '
    set -eu
    command -v arm-linux-gnueabi-gcc >/dev/null
    command -v arm-linux-gnueabi-g++ >/dev/null
    command -v arm-linux-gnueabi-readelf >/dev/null
    command -v arm-linux-gnueabi-objdump >/dev/null
    command -v cmake >/dev/null
    test -d /opt/sp16/sysroot
    echo "container-env: ok ($(arm-linux-gnueabi-g++ --version | head -n 1))"
  '
}

resolve_recipes() {
  target_arg=$1
  python3 - "$RECIPES_FILE" "$target_arg" <<'PYEOF'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    data = json.load(fh)

target = sys.argv[2]
recipes = data.get("recipes", [])
ids = [r["id"] for r in recipes]
if target == "all":
    for rid in ids:
        print(rid)
elif target in ids:
    print(target)
else:
    sys.stderr.write(f"error: unknown recipe '{target}'. Run --list to inspect recipes.\n")
    sys.exit(2)
PYEOF
}

build_one() {
  recipe_id=$1
  recipe_src="$SRC_ROOT/$recipe_id"
  if [ ! -d "$recipe_src" ]; then
    echo "error: source checkout missing for '$recipe_id' at $recipe_src" >&2
    exit 1
  fi

  meta=$(python3 - "$RECIPES_FILE" "$recipe_id" <<'PYEOF'
import json
import shlex
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    data = json.load(fh)

rid = sys.argv[2]
rec = next(r for r in data["recipes"] if r["id"] == rid)
bs = rec["buildSystem"]
if bs == "cmake":
    flags = rec.get("cmakeFlags", [])
elif bs == "make":
    flags = rec.get("makeFlags", [])
elif bs == "meson":
    flags = rec.get("mesonFlags", [])
elif bs == "autoconf":
    flags = rec.get("configureFlags", [])
else:
    flags = []
print(bs)
print(" ".join(shlex.quote(f) for f in flags))
print(rec.get("artifactGlob", "*.so"))
PYEOF
)
  build_sys=$(printf '%s\n' "$meta" | sed -n '1p')
  extra_flags=$(printf '%s\n' "$meta" | sed -n '2p')
  art_glob=$(printf '%s\n' "$meta" | sed -n '3p')

  mkdir -p "$OUT_DIR/$recipe_id" "build/lv2-armel/$recipe_id"
  echo "== cross-building $recipe_id ($build_sys) in $IMAGE"

  uid=$(id -u)
  gid=$(id -g)
  docker run --rm --user "$uid:$gid" \
    -e HOME="/work/build/lv2-armel/.home" \
    -e RECIPE_ID="$recipe_id" \
    -e BUILD_SYS="$build_sys" \
    -e EXTRA_FLAGS="$extra_flags" \
    -e ART_GLOB="$art_glob" \
    -e LV2_SRC="/work/$recipe_src" \
    -e LV2_BUILD="/work/build/lv2-armel/$recipe_id" \
    -e LV2_OUT="/work/$OUT_DIR/$recipe_id" \
    -e JOBS="${JOBS:-}" \
    -v "$REPO_ROOT:/work" -w /work "$IMAGE" sh -s <<'DOCKER_EOF'
set -eu
mkdir -p "$HOME" "$LV2_BUILD" "$LV2_OUT"
jobs=${JOBS:-$(nproc)}

export CC=arm-linux-gnueabi-gcc
export CXX=arm-linux-gnueabi-g++
export AR=arm-linux-gnueabi-ar
export RANLIB=arm-linux-gnueabi-ranlib
export STRIP=arm-linux-gnueabi-strip
export PKG_CONFIG=/usr/local/bin/sp16-pkg-config
export CFLAGS="-march=armv7-a -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=softfp -fvisibility=hidden -fPIC -O3"
export CXXFLAGS="$CFLAGS -fvisibility-inlines-hidden"
export LDFLAGS="-static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--as-needed -Wl,-rpath-link=/opt/sp16/sysroot/lib/arm-linux-gnueabi:/opt/sp16/sysroot/usr/lib/arm-linux-gnueabi"

case "$BUILD_SYS" in
  cmake)
    eval "cmake -S '$LV2_SRC' -B '$LV2_BUILD' -DCMAKE_TOOLCHAIN_FILE=/work/toolchain/lv2-cross/lv2-cross.cmake -DCMAKE_BUILD_TYPE=Release $EXTRA_FLAGS"
    cmake --build "$LV2_BUILD" -j"$jobs"
    cmake --install "$LV2_BUILD" --prefix "$LV2_OUT"
    ;;
  make)
    cp -r "$LV2_SRC/." "$LV2_BUILD/"
    eval "make -C '$LV2_BUILD' -j'$jobs' $EXTRA_FLAGS"
    eval "make -C '$LV2_BUILD' install PREFIX='$LV2_OUT' DESTDIR='' $EXTRA_FLAGS" || true
    ;;
  autoconf)
    cd "$LV2_BUILD"
    eval "'$LV2_SRC/configure' --prefix='$LV2_OUT' $EXTRA_FLAGS"
    make -j"$jobs"
    make install
    cd /work
    ;;
  meson)
    cat > "$LV2_BUILD/sp16-meson-cross.txt" <<'MESON_EOF'
[binaries]
c = 'arm-linux-gnueabi-gcc'
cpp = 'arm-linux-gnueabi-g++'
ar = 'arm-linux-gnueabi-ar'
strip = 'arm-linux-gnueabi-strip'
pkgconfig = '/usr/local/bin/sp16-pkg-config'

[host_machine]
system = 'linux'
cpu_family = 'arm'
cpu = 'armv7-a'
endian = 'little'

[properties]
sys_root = '/opt/sp16/sysroot'
MESON_EOF
    eval "meson setup '$LV2_BUILD' '$LV2_SRC' --cross-file '$LV2_BUILD/sp16-meson-cross.txt' --prefix='$LV2_OUT' --buildtype=release $EXTRA_FLAGS"
    meson compile -C "$LV2_BUILD" -j"$jobs"
    meson install -C "$LV2_BUILD"
    ;;
  *)
    echo "error: unsupported build system: $BUILD_SYS" >&2
    exit 1
    ;;
esac

found=0
for so in $(find "$LV2_OUT" -type f \( -name '*.so' -o -name '*.clap' \)); do
  found=1
  arm-linux-gnueabi-strip --strip-unneeded "$so"
  /work/toolchain/check-glibc.sh --allow-shared-plugin "$so"
done
if [ "$found" -eq 0 ]; then
  echo "error: no .so/.clap artifacts found in $LV2_OUT (expected $ART_GLOB)" >&2
  exit 1
fi
DOCKER_EOF
}

if [ "$#" -ne 1 ]; then
  usage
  exit 2
fi

case "$1" in
  --list)
    list_recipes
    ;;
  --verify-env)
    verify_env
    ;;
  -h|--help)
    usage
    ;;
  *)
    verify_env
    for rid in $(resolve_recipes "$1"); do
      build_one "$rid"
    done
    ;;
esac
