#!/bin/sh
# Primerja izhod vticnika iz te mape z izhodom iz druge kopije repoja (npr.
# izvoz HEAD: git archive HEAD | tar -x -C /tmp/head), bit za bitom: 1080p in
# 4K, RGBA8 in RGBA32F, privzeti parametri + 8 psevdonakljucnih scenarijev, na
# stenah: obicajna (~200 rezin), robni primeri, rezina skrcena v tocko, vse
# skrite. Primerja hash vsake slike (nic ne gre na disk); konca z nenicelno
# kodo, ce se kateri razlikuje. Razliko v posameznem primeru potem razisci z
# --dump DIR in --compare (samo za ta primer: 4K float je 133 MB na sliko).
#   tools/bench_slices/diff_vs.sh Chaser /tmp/head
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN="$1"
OTHER="$2"
[ -n "$PLUGIN" ] && [ -d "$OTHER/$PLUGIN" ] || { echo "usage: $0 Plugin OTHER_ROOT"; exit 2; }
SCRATCH="${BENCH_SCRATCH:-$HERE/build}"
OUT="$SCRATCH/diff_$PLUGIN"
mkdir -p "$OUT"
: > "$OUT/other.txt"
: > "$OUT/this.txt"
for mode in "" "--float"; do
	for wall in "" "--edge" "--edgepoint" "--hideall"; do
		"$HERE/bench.sh" "$PLUGIN" --root "$OTHER" --frames 10 --hash $mode $wall 1920x1080 3840x2160 | grep '^HASH' >> "$OUT/other.txt"
		"$HERE/bench.sh" "$PLUGIN" --frames 10 --hash $mode $wall 1920x1080 3840x2160 | grep '^HASH' >> "$OUT/this.txt"
	done
done
N=$(wc -l < "$OUT/this.txt" | tr -d ' ')
if diff "$OUT/other.txt" "$OUT/this.txt" > "$OUT/diff.txt"; then
	echo "$PLUGIN: $N images, all bit-identical"
else
	echo "$PLUGIN: DIFFERENT images ($N compared):"
	cat "$OUT/diff.txt"
	exit 1
fi
