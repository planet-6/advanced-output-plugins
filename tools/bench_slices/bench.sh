#!/bin/sh
# Prevede tools/bench_slices/bench_slices.cpp skupaj z izvorno kodo enega
# vticnika (-O3, kot Release) in ga zazene. Za primerjavo pred/po podaj
# --root z mapo, ki ima enako strukturo kot ta repo (npr. izvoz HEAD):
#   tools/bench_slices/bench.sh Chaser [--root DIR] [bench argumenti ...]
# Bench argumenti: [--slices N] [--blocks N] [--gpuquery] [--dump DIR] [--float] [--edge] [--edgepoint] [--hideall]
#                  [--scenarios N] [-v] [WxH ...]   ali   --compare A B [tol]
# Lazni HOME in izdelki gredo v $BENCH_SCRATCH (privzeto build/ ob skripti).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
PLUGIN="$1"
shift
ROOT="$REPO"
if [ "$1" = "--root" ]; then
	ROOT=$(cd "$2" && pwd)
	shift 2
fi
[ -d "$ROOT/$PLUGIN/src" ] || { echo "no such plugin: $ROOT/$PLUGIN"; exit 2; }
# Ime razreda in makro mape shaderjev: ChaserBlend -> ChaserBlendPlugin, CHASER_BLEND_SHADER_DIR.
DEFINE=$(echo "$PLUGIN" | sed 's/\([a-z]\)\([A-Z]\)/\1_\2/g' | tr '[:lower:]' '[:upper:]')_SHADER_DIR
SDK=""
# Tudi build-release/ (scripts/make_release.sh): sveza kopija repoja ima morda samo to.
for cand in "$REPO/$PLUGIN/build/vendor-ffgl/libffgl-sdk.a" "$REPO"/*/build/vendor-ffgl/libffgl-sdk.a "$REPO"/*/build-release/vendor-ffgl/libffgl-sdk.a; do
	if [ -f "$cand" ]; then SDK="$cand"; break; fi
done
[ -n "$SDK" ] || { echo "build any plugin first (needs build/vendor-ffgl/libffgl-sdk.a)"; exit 2; }
SCRATCH="${BENCH_SCRATCH:-$HERE/build}"
mkdir -p "$SCRATCH"
TINY=""
[ -f "$ROOT/$PLUGIN/vendor/tinyxml2/tinyxml2.cpp" ] && TINY="$ROOT/$PLUGIN/vendor/tinyxml2/tinyxml2.cpp"
NAME="bench_${PLUGIN}_$(echo "$ROOT" | cksum | cut -d' ' -f1)"
clang++ -std=c++17 -O3 -DNDEBUG -Wno-deprecated-declarations \
	-I"$ROOT/$PLUGIN/src" -I"$ROOT/$PLUGIN/vendor/tinyxml2" -I"$REPO/vendor/ffgl/source/lib" \
	-DPLUGIN_HEADER="\"${PLUGIN}Plugin.h\"" -DPLUGIN_CLASS="${PLUGIN}Plugin" \
	-D"$DEFINE"="\"$ROOT/$PLUGIN/shaders\"" \
	"$HERE/bench_slices.cpp" "$ROOT/$PLUGIN"/src/*.cpp $TINY "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$SCRATCH/$NAME"
"$SCRATCH/$NAME" --scratch "$SCRATCH" "$@"
