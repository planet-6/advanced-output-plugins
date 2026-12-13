#!/bin/bash
# Namestitev Planet 6 Advanced Output vticnikov iz razpakiranega zipa.
# Dvoklik v Finderju jo odpre v Terminalu. Kar naredi:
#  * poisce vse .bundle ob sebi (Plugins/*.bundle in *.bundle);
#  * ustvari "$HOME/Documents/Resolume Arena/Extra Effects", ce je ni (to
#    mapo Arena pregleda po privzetem);
#  * opozori, ce Arena tece (vticnike nalozi samo ob zagonu);
#  * novo kopijo z ditto skopira v zacasno mapo v cilju, ji odstrani
#    karanteno prenosa in preveri podpis; sele nato starejso kopijo istega
#    bundla premakne v Smeti, ce tega macOS ne dovoli, pa v
#    "Replaced Plugins" (nikoli rm -rf izven svoje zacasne mape), in novo
#    postavi na njeno mesto. Ce je zip razpakiran kar v cilju, le preveri;
#  * odstrani karanteno tudi z mape SequenceEditor ob sebi, da se njen
#    zaganjalnik odpre brez opozorila;
#  * na koncu izpise povzetek in pocaka na Enter.
#  * opozori na kopijo istega vticnika (isto ime ali CFBundleIdentifier) v
#    drugi mapi, ki jo Arena pregleduje (config.xml), in je ne spreminja.
set -u

HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
TARGET="${HOME}/Documents/Resolume Arena/Extra Effects"
STAMP="$(date +%Y%m%d-%H%M%S)"

say() { printf '%s\n' "$*"; }

finish() {
	say ""
	if [ -t 0 ]; then
		read -r -p "Press Enter to close this window. " _
	fi
	exit "$1"
}

# Prosto ime v mapi: "<ime> <cas>-<pid>", po potrebi s stevcem.
unique_path() {
	local dir="$1" base="$2" n=1 cand
	cand="$dir/$base $STAMP-$$"
	while [ -e "$cand" ] || [ -L "$cand" ]; do
		n=$((n + 1))
		cand="$dir/$base $STAMP-$$-$n"
	done
	printf '%s' "$cand"
}

# Starejso kopijo premakni v Smeti (~/.Trash). Ce macOS to zavrne (Terminal
# brez Full Disk Access), jo premakni v "Replaced Plugins" ob Extra Effects,
# ki je Arena ne pregleduje. Brisanja ni nikjer. Sporocilo gre v MOVED_TO.
MOVED_TO=""
move_aside() {
	local old="$1" name dest
	name="$(basename -- "$old")"
	if [ -d "$HOME/.Trash" ] && [ -w "$HOME/.Trash" ]; then
		dest="$(unique_path "$HOME/.Trash" "$name")"
		if mv -- "$old" "$dest" 2>/dev/null; then
			MOVED_TO="old copy moved to the Trash"
			return 0
		fi
	fi
	local aside="$HOME/Documents/Resolume Arena/Replaced Plugins"
	mkdir -p "$aside" 2>/dev/null || return 1
	dest="$(unique_path "$aside" "$name")"
	if mv -- "$old" "$dest" 2>/dev/null; then
		MOVED_TO="old copy moved to: $dest (you can delete it)"
		return 0
	fi
	return 1
}

# Mape, ki jih Arena se pregleduje (Preferences > PluginDirectories v
# config.xml), po ena v vrstici. Samo branje.
arena_plugin_dirs() {
	local cfg="$HOME/Documents/Resolume Arena/Preferences/config.xml"
	[ -f "$cfg" ] || return 0
	awk '/<ParamStrings name="PluginDirectories"/ { on = 1; next }
		on && /<\/ParamStrings>/ { on = 0 }
		on && /<Value value="/ { line = $0; sub(/.*<Value value="/, "", line); sub(/".*/, "", line); print line }' "$cfg" |
		sed -e 's/&quot;/"/g' -e "s/&apos;/'/g" -e 's/&lt;/</g' -e 's/&gt;/>/g' -e 's/&amp;/\&/g'
}

bundle_id() {
	/usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" "$1/Contents/Info.plist" 2>/dev/null
}

say "Planet 6 Advanced Output plugins: installer"
say "Target: $TARGET"
say ""

BUNDLES=()
for b in "$HERE"/Plugins/*.bundle "$HERE"/*.bundle; do
	[ -d "$b" ] && BUNDLES+=("$b")
done
if [ "${#BUNDLES[@]}" -eq 0 ]; then
	say "No .bundle files found next to this installer ($HERE)."
	say "Run it from inside the unzipped P6-AdvancedOutput folder."
	finish 1
fi

ARENA_RUNNING=0
if pgrep -x Arena >/dev/null 2>&1 || pgrep -x Avenue >/dev/null 2>&1; then
	ARENA_RUNNING=1
	say "WARNING: Resolume Arena is running. Installing works, but Arena loads"
	say "plugins only at startup: quit and restart it afterwards."
	say ""
fi

if ! mkdir -p "$TARGET"; then
	say "FAIL: cannot create $TARGET"
	finish 1
fi
TARGET_REAL="$(cd -- "$TARGET" && pwd -P)"
NESTED=0
case "$HERE/" in
	"$TARGET_REAL"/?*/) NESTED=1 ;;
esac

OK=()
FAILED=()
for src in "${BUNDLES[@]}"; do
	name="$(basename -- "$src")"
	dest="$TARGET_REAL/$name"
	src_dir_real="$(cd -- "$(dirname -- "$src")" && pwd -P)"

	# Zip razpakiran kar v Extra Effects: vir in cilj sta ista mapa. Nic ne
	# premikaj, samo odstrani karanteno in preveri podpis na mestu.
	if [ "$src_dir_real" = "$TARGET_REAL" ]; then
		xattr -dr com.apple.quarantine "$dest" 2>/dev/null
		if codesign --verify --deep --strict "$dest" >/dev/null 2>&1; then
			say "OK   $name (already in Extra Effects, checked in place)"
			OK+=("$name")
		else
			say "FAIL $name: signature check failed (the download may be damaged)"
			FAILED+=("$name")
		fi
		continue
	fi

	# Najprej nova kopija v zacasno mapo znotraj cilja in preverjanje; staro
	# kopijo umaknemo sele potem, zato vsaka napaka pusti staro na mestu.
	tmp="$(mktemp -d "$TARGET_REAL/.p6-install.XXXXXX")" || { say "FAIL $name: cannot write to $TARGET"; FAILED+=("$name"); continue; }
	# ob prekinitvi (Ctrl-C, zaprto okno) pobrisemo samo svojo zacasno mapo
	trap '[ -n "${tmp:-}" ] && rm -rf "$tmp"; exit 130' INT HUP TERM
	if ! ditto "$src" "$tmp/$name"; then
		say "FAIL $name: copy failed (old copy, if any, left in place)"
		rm -rf "$tmp"
		FAILED+=("$name")
		continue
	fi
	xattr -dr com.apple.quarantine "$tmp/$name" 2>/dev/null
	if ! codesign --verify --deep --strict "$tmp/$name" >/dev/null 2>&1; then
		say "FAIL $name: signature check failed, the download may be damaged (old copy, if any, left in place)"
		rm -rf "$tmp"
		FAILED+=("$name")
		continue
	fi
	replaced=""
	if [ -L "$dest" ]; then
		# Simbolna povezava (razvojna namestitev, scripts/install_dev.sh):
		# odstrani samo povezavo v ciljni mapi, nikoli tega, na kar kaze.
		if ! rm -- "$dest"; then
			say "FAIL $name: could not remove the old symlink"
			rm -rf "$tmp"
			FAILED+=("$name")
			continue
		fi
		replaced=" (replaced a symlink to a development build)"
	elif [ -e "$dest" ]; then
		if ! move_aside "$dest"; then
			say "FAIL $name: could not move the old copy out of the way (left in place)"
			rm -rf "$tmp"
			FAILED+=("$name")
			continue
		fi
		replaced=" ($MOVED_TO)"
	fi
	if ! mv -- "$tmp/$name" "$dest"; then
		say "FAIL $name: could not move the new copy into place"
		rm -rf "$tmp"
		FAILED+=("$name")
		continue
	fi
	rmdir "$tmp" 2>/dev/null
	tmp=""
	trap - INT HUP TERM
	say "OK   $name$replaced"
	OK+=("$name")
done

# Zaganjalnik urejevalnika ob sebi naj se odpre brez opozorila Gatekeeperja.
if [ -d "$HERE/SequenceEditor" ]; then
	xattr -dr com.apple.quarantine "$HERE/SequenceEditor" 2>/dev/null
fi

say ""
say "Installed ${#OK[@]} of ${#BUNDLES[@]} plugins into:"
say "  $TARGET"
if [ "${#FAILED[@]}" -gt 0 ]; then
	say "Not installed: ${FAILED[*]}"
fi
# Isti vticnik se kje drugje, kjer ga Arena najde: samo opozori.
DUPES=()
SCAN_DIRS=("$TARGET_REAL")
while IFS= read -r d; do
	[ -n "$d" ] && [ -d "$d" ] || continue
	d="$(cd -- "$d" && pwd -P)"
	[ "$d" = "$TARGET_REAL" ] || SCAN_DIRS+=("$d")
done < <(arena_plugin_dirs)
for d in "${SCAN_DIRS[@]}"; do
	for b in "$d"/*.bundle; do
		[ -e "$b" ] || [ -L "$b" ] || continue
		bname="$(basename -- "$b")"
		bid="$(bundle_id "$b")"
		for src in "${BUNDLES[@]}"; do
			sname="$(basename -- "$src")"
			sid="$(bundle_id "$src")"
			if [ "$d" = "$TARGET_REAL" ]; then
				# V cilju je isto ime nasa nova kopija; isti ID pod drugim imenom ne.
				[ "$bname" != "$sname" ] && [ -n "$bid" ] && [ "$bid" = "$sid" ] && DUPES+=("$b")
			elif [ "$bname" = "$sname" ] || { [ -n "$bid" ] && [ "$bid" = "$sid" ]; }; then
				DUPES+=("$b")
			fi
		done
	done
done
if [ "${#DUPES[@]}" -gt 0 ]; then
	say ""
	say "WARNING: Arena also scans these copies of the same plugins:"
	printf '%s\n' "${DUPES[@]}" | sort -u | sed 's/^/  /'
	say "Arena may load the older one instead. They were not touched: remove"
	say "them (or that folder from Arena's plugin folders) if you do not need them."
fi
if [ "$NESTED" = 1 ]; then
	say ""
	say "WARNING: this unzipped folder is inside Extra Effects:"
	say "  $HERE"
	say "Arena could load its plugins a second time. Move that folder out of"
	say "Extra Effects (for example to Downloads) before starting Arena."
fi
say ""
if [ "$ARENA_RUNNING" = 1 ]; then
	say ">>> Restart Resolume Arena now: it is running and has not seen the new plugins."
else
	say ">>> Restart Resolume Arena (or start it) to load the plugins."
fi
say "Effects: search \"Planet 6\" in the Effects browser."
say "Blend modes: \"P6 ... Blend\" in any layer's or effect's Blend Mode dropdown."
say ""
say "Sequence Editor: move the SequenceEditor folder somewhere permanent, then"
say "double-click \"Start Sequence Editor.command\" inside it (needs Python 3:"
say "xcode-select --install). See INSTALL.txt."
if [ "${#FAILED[@]}" -gt 0 ]; then
	finish 1
fi
finish 0
