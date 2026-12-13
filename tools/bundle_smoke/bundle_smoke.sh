#!/bin/sh
# Prevede tools/bundle_smoke/bundle_smoke.cpp (univerzalno, arm64 + x86_64) in
# z njim nalozi podane .bundle datoteke tako, kot jih nalozi Arena (dlopen,
# plugMain, InitGL, ProcessOpenGL). Na Apple Silicon z Rosetto zazene se
# x86_64 rezino, da preveri tudi Intel del univerzalnega bundla.
#   tools/bundle_smoke/bundle_smoke.sh [-v] [--native-only] BUNDLE [BUNDLE ...]
# Lazni HOME in izdelki gredo v $SMOKE_SCRATCH (privzeto build/ ob skripti);
# pravih nastavitev Resolume ali urejevalnika se ne dotakne.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
SCRATCH="${SMOKE_SCRATCH:-$HERE/build}"
mkdir -p "$SCRATCH"
NATIVE_ONLY=0
VERBOSE=""
while [ $# -gt 0 ]; do
	case "$1" in
		-v) VERBOSE="-v"; shift ;;
		--native-only) NATIVE_ONLY=1; shift ;;
		*) break ;;
	esac
done
[ $# -gt 0 ] || { echo "usage: $0 [-v] [--native-only] BUNDLE [BUNDLE ...]"; exit 2; }
BIN="$SCRATCH/bundle_smoke"
clang++ -std=c++17 -O1 -Wall -Wno-deprecated-declarations -arch arm64 -arch x86_64 \
	-I"$REPO/vendor/ffgl/source/lib" \
	"$HERE/bundle_smoke.cpp" -framework OpenGL \
	-o "$BIN"
echo "== $(uname -m) (native)"
"$BIN" --scratch "$SCRATCH/native" $VERBOSE "$@"
if [ "$NATIVE_ONLY" = 0 ] && [ "$(uname -m)" = "arm64" ]; then
	if arch -x86_64 /usr/bin/true 2>/dev/null; then
		echo "== x86_64 (Rosetta)"
		arch -x86_64 "$BIN" --scratch "$SCRATCH/x86_64" $VERBOSE "$@"
	else
		echo "== x86_64 skipped: Rosetta is not installed"
	fi
fi
