#!/bin/bash
# Zagon urejevalnika z dvoklikom v Finderju, brez namestitve (za uporabnike
# izdaje, ki nimajo ukaza `chaser`). Odpre se v Terminalu: zazene server.py v
# tej mapi, ko odgovarja, odpre http://localhost:<vrata> v privzetem
# brskalniku in caka. Zapiranje okna ali Ctrl-C ustavi streznik.
# Vrata: CHASER_EDITOR_PORT (privzeto 8765), enako kot chaser-editor.
set -u

HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
PORT="${CHASER_EDITOR_PORT:-8765}"
URL="http://localhost:${PORT}"

finish() {
	echo ""
	if [ -t 0 ]; then
		read -r -p "Press Enter to close this window. " _
	fi
	exit "$1"
}

responding() {
	curl -fsS -m 2 -o /dev/null "${URL}/api/sequences" 2>/dev/null
}

# Python 3.9 ali novejsi; /usr/bin/python3 brez Xcode Command Line Tools je le
# nadomestek, ki ponudi namestitev, zato ga preizkusimo, ne samo poiscemo.
PY=""
for candidate in "${CHASER_PYTHON:-}" "$(command -v python3 2>/dev/null)" \
	/opt/homebrew/bin/python3 /usr/local/bin/python3 /usr/bin/python3; do
	[ -n "$candidate" ] && [ -x "$candidate" ] || continue
	if "$candidate" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 9) else 1)' >/dev/null 2>&1; then
		PY="$candidate"
		break
	fi
done
if [ -z "$PY" ]; then
	echo "Python 3.9 or newer was not found."
	echo "Install the Xcode Command Line Tools (in Terminal: xcode-select --install)"
	echo "or Python from python.org, then double-click this file again."
	finish 1
fi

if responding; then
	echo "The Sequence Editor is already running at ${URL}; opening it."
	open "$URL"
	finish 0
fi

"$PY" "$HERE/server.py" --port "$PORT" &
SERVER_PID=$!
trap 'kill "$SERVER_PID" 2>/dev/null' EXIT
trap 'exit 0' INT TERM HUP

for _ in $(seq 1 100); do
	responding && break
	kill -0 "$SERVER_PID" 2>/dev/null || break
	sleep 0.1
done
if ! responding; then
	echo "The editor did not start on port ${PORT} (see the messages above)."
	echo "If another program uses that port, run: CHASER_EDITOR_PORT=8766 \"$0\""
	finish 1
fi

open "$URL"
echo ""
echo "Sequence Editor: ${URL}"
echo "Keep this window open while you edit. Close it or press Ctrl-C to stop the editor."
wait "$SERVER_PID"
