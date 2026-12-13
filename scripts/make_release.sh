#!/bin/sh
# Pripravi izdajo za GitHub Releases (samo izdelke, ne same izdaje):
#   scripts/make_release.sh [--skip-tests] [--per-plugin] [--allow-dirty] vX.Y.Z
#
# Kaj naredi:
#  1. vsak od enajstih vticnikov zgradi v SVOJI mapi <Plugin>/build-release,
#     vsakic od zacetka (Release, univerzalno arm64 + x86_64, macOS 11+,
#     shaderji v Contents/Resources bundla, verzija X.Y.Z v Info.plist).
#     Obicajnih map build/, katerih bundli so povezani v Arena, se ne dotakne;
#  2. vsak bundle podpise ad hoc (codesign -s -) in preveri: lipo -archs,
#     codesign --verify --deep --strict, verzija v Info.plist, shaderji v
#     Resources, nobene absolutne poti tega Maca v binarni datoteki;
#  3. razen z --skip-tests: testi Wiper in Delayer, kratek tools/bench_slices
#     za vsak vticnik (navadna stena in vse skrito) in tools/bundle_smoke na
#     zgrajenih bundlih (nalozi jih kot Arena, nativno in prek Rosette);
#  4. v dist/<verzija>/ zapise P6-AdvancedOutput-<verzija>-macOS.zip (vseh 11
#     bundlov v Plugins/, Install.command, Sequence Editor brez razvojnih
#     datotek, INSTALL.txt, USER_GUIDE.txt), z --per-plugin se po en zip za
#     vsak vticnik, ter SHA256SUMS in RELEASE_NOTES.md (iz
#     release/RELEASE_NOTES-<verzija>.md s pripetimi kontrolnimi vsotami).
# Umazano delovno drevo zavrne, razen z --allow-dirty (izdaja mora ustrezati
# commitu). Nic ne commita, ne oznaci (tag) in ne objavi.
set -eu

REPO=$(cd "$(dirname "$0")/.." && pwd)
PLUGINS="Chaser Bumper Random Outliner Tiler Sampler Wiper Delayer ChaserBlend BumperBlend RandomBlend"
JOBS=4
SKIP_TESTS=0
PER_PLUGIN=0
ALLOW_DIRTY=0
VERSION=""

usage() {
	echo "usage: $0 [--skip-tests] [--per-plugin] [--allow-dirty] vX.Y.Z"
	exit 2
}

while [ $# -gt 0 ]; do
	case "$1" in
		--skip-tests) SKIP_TESTS=1 ;;
		--per-plugin) PER_PLUGIN=1 ;;
		--allow-dirty) ALLOW_DIRTY=1 ;;
		-h|--help) usage ;;
		-*) echo "unknown option: $1"; usage ;;
		*) [ -z "$VERSION" ] || usage; VERSION="$1" ;;
	esac
	shift
done
[ -n "$VERSION" ] || usage
echo "$VERSION" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+$' || { echo "version must look like v1.2.3, got '$VERSION'"; exit 2; }
BUNDLE_VERSION="${VERSION#v}"

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

# ---- predpogoji ------------------------------------------------------------
[ "$(uname -s)" = "Darwin" ] || fail "macOS only"
for tool in cmake clang++ codesign lipo ditto shasum strings unzip; do
	command -v "$tool" >/dev/null 2>&1 || fail "$tool not found"
done
[ -f "$REPO/vendor/ffgl/CMakeLists.txt" ] || fail "vendor/ffgl is empty: git submodule update --init --recursive"
REL="$REPO/release"
NOTES_SRC="$REL/RELEASE_NOTES-$VERSION.md"
for f in "$REL/INSTALL.txt" "$REL/USER_GUIDE.txt" "$REL/Install.command" "$NOTES_SRC"; do
	[ -f "$f" ] || fail "missing $f (write the release notes for $VERSION first)"
done
DIRTY=$(git -C "$REPO" status --porcelain 2>/dev/null) || fail "not a git checkout"
if [ -n "$DIRTY" ]; then
	if [ "$ALLOW_DIRTY" = 1 ]; then
		echo "WARNING: uncommitted changes; building them anyway (--allow-dirty):"
		echo "$DIRTY" | sed 's/^/   /'
	else
		echo "$DIRTY" | sed 's/^/   /'
		fail "the working tree has uncommitted changes; commit them or pass --allow-dirty"
	fi
fi
COMMIT=$(git -C "$REPO" rev-parse --short HEAD)
echo "Release $VERSION (bundle version $BUNDLE_VERSION) from commit $COMMIT"

WORK=$(mktemp -d "${TMPDIR:-/tmp}/p6-release.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

# ---- 1 + 2: gradnja, podpis, preverjanje -------------------------------------
for p in $PLUGINS; do
	src="$REPO/$p"
	bld="$src/build-release"
	bundle="$bld/$p.bundle"
	bin="$bundle/Contents/MacOS/$p"
	echo "== build $p"
	# Vedno od zacetka: v bundlu ne sme ostati nic od prejsnje gradnje.
	rm -rf "$bld"
	cmake -S "$src" -B "$bld" \
		-DCMAKE_BUILD_TYPE=Release \
		"-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" \
		-DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
		-DP6_SHADERS_IN_BUNDLE=ON \
		-DP6_BUNDLE_VERSION="$BUNDLE_VERSION" >"$WORK/configure_$p.log" 2>&1 \
		|| { tail -30 "$WORK/configure_$p.log"; fail "$p: cmake configure"; }
	cmake --build "$bld" --target "$p" -j "$JOBS" >"$WORK/build_$p.log" 2>&1 \
		|| { grep -E 'error|Error' "$WORK/build_$p.log" | head -30; fail "$p: build"; }
	[ -f "$bin" ] || fail "$p: $bin was not produced"

	codesign --force --sign - --timestamp=none "$bundle" >"$WORK/sign_$p.log" 2>&1 \
		|| { cat "$WORK/sign_$p.log"; fail "$p: codesign"; }
	archs=$(lipo -archs "$bin" 2>&1) || fail "$p: lipo -archs: $archs"
	case " $archs " in *" arm64 "*) ;; *) fail "$p: no arm64 slice (lipo: $archs)" ;; esac
	case " $archs " in *" x86_64 "*) ;; *) fail "$p: no x86_64 slice (lipo: $archs)" ;; esac
	codesign --verify --deep --strict "$bundle" >"$WORK/verify_$p.log" 2>&1 \
		|| { cat "$WORK/verify_$p.log"; fail "$p: codesign --verify --deep --strict"; }
	short=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$bundle/Contents/Info.plist" 2>&1) || fail "$p: Info.plist: $short"
	long=$(/usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$bundle/Contents/Info.plist" 2>&1) || fail "$p: Info.plist: $long"
	[ "$short" = "$BUNDLE_VERSION" ] && [ "$long" = "$BUNDLE_VERSION" ] || fail "$p: Info.plist version $short/$long, expected $BUNDLE_VERSION"
	for s in "$src"/shaders/*.vert "$src"/shaders/*.frag; do
		cmp -s "$s" "$bundle/Contents/Resources/$(basename "$s")" || fail "$p: $(basename "$s") missing or different in Contents/Resources"
	done
	# Nobena absolutna pot tega Maca (npr. razvojna mapa s shaderji) ne sme
	# ostati v binarni datoteki: na drugem Macu je ni. Najprej v datoteko, da
	# grep -q ne prekine cevi.
	strings -a "$bin" >"$WORK/strings_$p.txt"
	if grep -e "$REPO" -e "$HOME" -e '/Users/' "$WORK/strings_$p.txt" >"$WORK/paths_$p.txt"; then
		head -5 "$WORK/paths_$p.txt"
		fail "$p: absolute local path in the binary"
	fi
	echo "   $archs, ad-hoc signed, version $short, shaders in Resources"
done

# ---- 3: testi -------------------------------------------------------------------
if [ "$SKIP_TESTS" = 0 ]; then
	T="$WORK/tests"
	mkdir -p "$T"
	echo "== tests"
	"$REPO/Wiper/tools/run_tests.sh" >"$T/wiper.log" 2>&1 || { tail -30 "$T/wiper.log"; fail "Wiper tests"; }
	echo "   Wiper: $(tail -1 "$T/wiper.log")"
	"$REPO/Delayer/tools/run_tests.sh" >"$T/delayer.log" 2>&1 || { tail -30 "$T/delayer.log"; fail "Delayer tests"; }
	echo "   Delayer: $(tail -1 "$T/delayer.log")"
	for p in $PLUGINS; do
		for wall in "" "--hideall"; do
			log="$T/bench_${p}${wall}.log"
			BENCH_SCRATCH="$T/bench" "$REPO/tools/bench_slices/bench.sh" "$p" --blocks 2 $wall 1920x1080 >"$log" 2>&1 \
				|| { grep -E '^FAIL|error' "$log" | head -20; fail "bench_slices $p $wall"; }
			if grep -q '^FAIL' "$log"; then
				grep '^FAIL' "$log"
				fail "bench_slices $p $wall"
			fi
		done
		echo "   bench_slices $p: $(grep -E '^1920x1080' "$T/bench_${p}.log" | tr '\t' ' ' | cut -c1-64)"
	done
	set --
	for p in $PLUGINS; do set -- "$@" "$REPO/$p/build-release/$p.bundle"; done
	SMOKE_SCRATCH="$T/smoke" "$REPO/tools/bundle_smoke/bundle_smoke.sh" "$@" || fail "bundle_smoke"
else
	echo "== tests skipped (--skip-tests)"
fi

# ---- 4: paket -----------------------------------------------------------------
DIST="$REPO/dist/$VERSION"
NAME="P6-AdvancedOutput-$VERSION-macOS"
rm -rf "$DIST"
mkdir -p "$DIST"
PKG="$WORK/stage/$NAME"
mkdir -p "$PKG/Plugins" "$PKG/SequenceEditor/static"
for p in $PLUGINS; do
	ditto "$REPO/$p/build-release/$p.bundle" "$PKG/Plugins/$p.bundle"
done
# Sequence Editor: samo kar potrebuje za zagon in namestitev (install.sh
# prevede app iz ChaserEditorApp.m in vzame AppIcon.icns), brez predpomnilnikov,
# .impeccable, DESIGN.md/PRODUCT.md ali make_icon.py. static/ po git ls-files,
# da ne pride zraven nic nesledenega.
ED="$REPO/Chaser/SequenceEditor"
for f in server.py chaser-editor install.sh ChaserEditorApp.m AppIcon.icns "Start Sequence Editor.command"; do
	cp "$ED/$f" "$PKG/SequenceEditor/$f"
done
git -C "$REPO" ls-files "Chaser/SequenceEditor/static" | while read -r f; do
	cp "$REPO/$f" "$PKG/SequenceEditor/static/$(basename "$f")"
done
[ -f "$PKG/SequenceEditor/static/index.html" ] || fail "editor static files missing"
# Urejevalnik najde static/ in server.py relativno na sebe; absolutna pot tega
# Maca bi pomenila, da na drugem ne dela.
if grep -rIn -e "$REPO" -e "$HOME" -e '/Users/' "$PKG/SequenceEditor" >"$WORK/editor_paths.txt"; then
	head -5 "$WORK/editor_paths.txt"
	fail "absolute local path in the Sequence Editor files"
fi
cp "$REL/Install.command" "$PKG/Install.command"
sed "s/@VERSION@/$VERSION/g" "$REL/INSTALL.txt" >"$PKG/INSTALL.txt"
sed "s/@VERSION@/$VERSION/g" "$REL/USER_GUIDE.txt" >"$PKG/USER_GUIDE.txt"
chmod 644 "$PKG"/*.txt "$PKG"/SequenceEditor/server.py "$PKG"/SequenceEditor/ChaserEditorApp.m "$PKG"/SequenceEditor/AppIcon.icns "$PKG"/SequenceEditor/static/*
chmod 755 "$PKG/Install.command" "$PKG/SequenceEditor/chaser-editor" "$PKG/SequenceEditor/install.sh" "$PKG/SequenceEditor/Start Sequence Editor.command"

# Brez razsirjenih atributov (com.apple.provenance ...), virov in ACL: plain
# unzip bi sicer pustil ._* datoteke v bundlu in codesign --verify bi padel.
xattr -cr "$PKG"
DITTO_ZIP="ditto -c -k --norsrc --noextattr --noacl --keepParent"
$DITTO_ZIP "$PKG" "$DIST/$NAME.zip"
if [ "$PER_PLUGIN" = 1 ]; then
	for p in $PLUGINS; do
		$DITTO_ZIP "$PKG/Plugins/$p.bundle" "$DIST/P6-$p-$VERSION-macOS.zip"
	done
fi
for z in "$DIST"/*.zip; do
	unzip -l "$z" >"$WORK/list.txt"
	if grep -e '/\._' -e '__MACOSX' "$WORK/list.txt" >"$WORK/appledouble.txt"; then
		head -5 "$WORK/appledouble.txt"
		fail "$(basename "$z") contains AppleDouble entries"
	fi
done

( cd "$DIST" && shasum -a 256 ./*.zip | sed 's#  \./#  #' >SHA256SUMS )
{
	cat "$NOTES_SRC"
	printf '\n## Checksums (SHA-256)\n\n```\n'
	cat "$DIST/SHA256SUMS"
	printf '```\n'
} | sed "s/@VERSION@/$VERSION/g" >"$DIST/RELEASE_NOTES.md"

echo "== done: $DIST"
ls -l "$DIST"
