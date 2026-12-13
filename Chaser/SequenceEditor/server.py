#!/usr/bin/env python3
"""Chaser Sequence Editor -- lightweight local web tool for building Chaser
chase sequences by clicking real slices (read straight from Resolume's
Advanced Output ScreenSetup XML) instead of typing slice names by hand.

Deliberately Python standard library only (http.server, xml.etree,
json) -- no pip install, runs on any macOS with system Python 3. Fully
decoupled from the FFGL Chaser plugin: this only ever reads the same
screensetup XML and writes ChaserSequences.json; the plugin reads that JSON
independently and has zero runtime dependency on this server being alive.

Two files are involved, and the split is the whole design:

  ChaserProjects.json   the editor's own file. Several named projects, each
                        with its own snapshot of the slice layout, its own
                        hand-built sequences and its own hidden-slice list.
                        The plugins never read this.

  ChaserSequences.json  the plugins' file, exactly the shape it has always
                        been. Written from whichever project is active, with
                        the generated pattern sequences (L-R, PINGPONG, ...)
                        merged in. No FFGL code changed for any of this: the
                        C++ parser already skips object keys it doesn't know,
                        so the "generated" tag rides along invisibly.

Usage:
    python3 server.py [--screensetup PATH] [--sequences PATH]
                      [--projects PATH] [--port 8765]
    Then open http://localhost:8765 in a browser.
"""
import argparse
import base64
import binascii
import hashlib
import json
import os
import re
import sys
import tempfile
import threading
import time
import xml.etree.ElementTree as ET
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

STATIC_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "static")

# Anything in static/ with one of these extensions is served, resolved per
# request. This used to be a hand-written {path: filename} table, and that was
# a trap: every other edit under static/ takes effect the moment you reload the
# page, but ADDING a file also needed the Python process restarted, because the
# table was built at import time. Splitting pixelmap.js and inspector.js out of
# app.js hit exactly that -- a long-running server 404'd the two new scripts, so
# they never loaded, and the page came up with no projects, no slices, and a
# dead "+ New" button. Nothing in the UI could have explained that.
STATIC_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
}


def resolve_static(path):
    """(filename, content_type) for a request path, or None.

    basename() only and an extension whitelist, so a crafted path can't walk
    out of static/ -- same reasoning as resolve_source(). This only ever
    listens on 127.0.0.1, but the page is HTML served to a browser and getting
    it right costs one function call."""
    if path in ("/", "/index.html"):
        name = "index.html"
    else:
        name = os.path.basename(path)
    ext = os.path.splitext(name)[1].lower()
    if ext not in STATIC_TYPES:
        return None
    if not os.path.isfile(os.path.join(STATIC_DIR, name)):
        return None
    return name, STATIC_TYPES[ext]


def version_asset_urls(html):
    """Stamp every local script/stylesheet URL in index.html with its mtime.

    The app fetches the page itself with the cache bypassed, but WKWebView was
    still free to take app.js/style.css out of its disk cache, which it keeps
    across launches -- so an edited editor could come up looking unchanged.
    A URL that changes whenever its file does can never be served stale.
    resolve_static() ignores the query string, so nothing else changes."""
    def stamp(match):
        name = os.path.basename(match.group(2))
        try:
            mtime = int(os.path.getmtime(os.path.join(STATIC_DIR, name)))
        except OSError:
            return match.group(0)
        return '%s"/%s?v=%d"' % (match.group(1), name, mtime)
    text = html.decode("utf-8")
    return re.sub(r'((?:src|href)=)"/([^"?]+\.(?:js|css))"', stamp, text).encode("utf-8")


def default_screensetup_path():
    return os.path.expanduser("~/Documents/Resolume Arena/Preferences/AdvancedOutput.xml")


def default_sequences_path():
    return os.path.expanduser("~/Documents/Resolume Arena/Preferences/ChaserSequences.json")


def default_projects_path():
    return os.path.expanduser("~/Documents/Resolume Arena/Preferences/ChaserProjects.json")


def assets_dir():
    """Logos dropped into the pixelmap editor. Kept as real files next to
    the editor's own JSON rather than base64 inside it: a logo is easily
    100 KB, and ChaserProjects.json is read on every page load."""
    return os.path.expanduser("~/Documents/Resolume Arena/Preferences/ChaserAssets")


def default_pixelmap_dir():
    return os.path.expanduser("~/Documents/Resolume Arena/Pixelmaps")


def status_dir():
    """Where every running plugin instance drops a small status file
    (`<plugin>-<pid>-<instance>.json`, rewritten about once a second). Read by
    the editor's Monitor; nothing here ever writes into it."""
    return os.path.expanduser("~/Documents/Resolume Arena/Preferences/ChaserStatus")


# A status file older than this is an instance that stopped reporting: the
# effect was removed, the layer stopped rendering, or Resolume quit. Plugins
# rewrite theirs about once a second, so 5 s is several missed beats.
STATUS_MAX_AGE_S = 5.0
# A status file is ~400 bytes. Anything far bigger is not one of ours, and
# reading it twice a second for nothing is not free.
STATUS_MAX_BYTES = 64 * 1024


def pid_alive(pid):
    """True when a process with this pid exists (or exists and is not ours to
    signal). Signal 0 delivers nothing; it only asks the kernel."""
    if not isinstance(pid, int) or pid <= 0:
        return False
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except (PermissionError, OSError):
        return True
    return True


# <plugin>-<pid>-<instance>.json, exactly what StatusWriter.h names them.
STATUS_NAME_RE = re.compile(r"^([A-Za-z0-9]+)-([0-9]+)-([0-9]+)\.json$")


def read_live_status(directory=None, now=None, reap=True):
    """(live, idle): parsed status files, split by age.

    live  updatedAt under STATUS_MAX_AGE_S old -- an instance Resolume is
          rendering right now (a plugin only writes from ProcessOpenGL).
    idle  older, but its process is still alive: the effect is in the
          composition and simply not being rendered (layer off, clip not
          playing). Shown dimmed rather than dropped -- "is my instance even
          there?" is the question the Monitor exists to answer.

    A stale file whose pid is dead was left behind by a Resolume that crashed
    or was killed (a clean exit deletes its own); it is removed here, and only
    then: never a fresh file, never one whose name is not exactly
    <plugin>-<pid>-<instance>.json with that same pid inside.

    Basename-only and inside status_dir(), like every other file this server
    reads on the page's behalf. Dotfiles are skipped (the plugins write
    ".<name>.tmp" and rename it), and so is anything malformed: the plugins
    write atomically, but a file that is broken anyway must never take the
    Monitor down with it. A timestamp in the future by more than the live
    margin is a clock or a file that cannot be trusted, and is skipped too."""
    directory = directory or status_dir()
    now = time.time() if now is None else now
    try:
        names = sorted(os.listdir(directory))
    except OSError:
        return [], []
    live, idle = [], []
    for name in names:
        name = os.path.basename(name)
        if name.startswith(".") or not name.endswith(".json"):
            continue
        full = os.path.join(directory, name)
        try:
            if not os.path.isfile(full) or os.path.islink(full) or os.path.getsize(full) > STATUS_MAX_BYTES:
                continue
            with open(full, "r", encoding="utf-8") as f:
                data = json.load(f)
        except (OSError, ValueError):
            continue
        if not isinstance(data, dict):
            continue
        updated = data.get("updatedAt")
        if not isinstance(updated, (int, float)) or isinstance(updated, bool):
            continue
        age = now - float(updated)
        if age <= -STATUS_MAX_AGE_S:
            continue
        entry = {"file": name, "age": round(max(0.0, age), 1)}
        # Only the documented keys, each only with the type it is documented
        # with: the page renders these, and a stray object must not reach it.
        # Every plugin writes a different subset (Sampler: project, view,
        # slices, geometryFile only); a missing key is simply absent here.
        for key in ("plugin", "project", "view", "sequence", "pattern", "envelope", "mode", "geometryFile"):
            if isinstance(data.get(key), str):
                entry[key] = data[key]
        for key in ("instance", "pid", "stepIndex", "stepCount", "slices", "selected"):
            value = data.get(key)
            if isinstance(value, (int, float)) and not isinstance(value, bool):
                entry[key] = int(value)
        if isinstance(data.get("step"), (int, float)) and not isinstance(data.get("step"), bool):
            entry["step"] = float(data["step"])
        entry["updatedAt"] = float(updated)
        if age < STATUS_MAX_AGE_S:
            live.append(entry)
            continue
        match = STATUS_NAME_RE.match(name)
        pid = entry.get("pid")
        if match and pid is not None and int(match.group(2)) == pid and not pid_alive(pid):
            if reap:
                try:
                    os.remove(full)
                except OSError:
                    pass
            continue
        entry["idle"] = True
        idle.append(entry)
    return live, idle


def ensure_status_dir():
    """Creates ChaserStatus/ at server start, when Preferences exists.

    The plugins create it themselves on their first write -- but that one
    mkdir moves the Preferences directory's mtime, and every plugin re-lists
    its Project dropdown when that mtime moves. Doing it here, before the
    show, keeps even that single re-list out of a live set. Never creates
    Preferences itself: without it this is no Resolume install."""
    directory = status_dir()
    if os.path.isdir(os.path.dirname(directory)) and not os.path.isdir(directory):
        try:
            os.mkdir(directory)
        except OSError:
            pass


# The live output's geometry file, cached on the pointer's mtime: the Monitor
# polls twice a second and asks which file Resolume's live setup really reads,
# which can mean parsing an XML file. Only a changed pointer changes the answer.
_live_geometry_cache = {"key": None, "path": ""}


def live_geometry_path(screensetup_path):
    key = (screensetup_path, file_mtime(screensetup_path))
    if _live_geometry_cache["key"] != key:
        _live_geometry_cache["key"] = key
        _live_geometry_cache["path"] = resolve_geometry_path(screensetup_path)
    return _live_geometry_cache["path"]


def pixelmap_export_check(folder, names):
    """What an export of `names` into `folder` would do, without doing it.

    Read-only: it only stats files. Names are reduced to their basename and
    must be .png, exactly like the save itself, so nothing here can look
    outside the chosen folder. Returns, per name, whether it already exists,
    and the smallest version N >= 2 for which "<stem>-vN.png" is free for
    EVERY name -- one export is one version, so its files share a number.
    The unversioned file counts as v1, which is why the first suffix is -v2."""
    target_dir = os.path.expanduser(str(folder or default_pixelmap_dir()))
    clean = []
    for name in names:
        base = os.path.basename(str(name))
        if not base or os.path.splitext(base)[1].lower() != ".png":
            return None
        clean.append(base)

    def exists(base):
        return os.path.isfile(os.path.join(target_dir, base))

    next_version = 2
    while next_version < 10000:
        if not any(exists("%s-v%d.png" % (os.path.splitext(b)[0], next_version)) for b in clean):
            break
        next_version += 1

    home = os.path.expanduser("~")
    display = target_dir
    if display == home or display.startswith(home + os.sep):
        display = "~" + display[len(home):]
    return {
        "folder": target_dir,
        "displayFolder": display,
        "exists": [exists(b) for b in clean],
        "nextVersion": next_version,
    }


def screensetup_presets_dirs():
    """Where Resolume puts screen setups saved from the dropdown in the top
    left of the Advanced Output window. Reading these directly is what lets a
    project be edited without Arena having that setup loaded -- otherwise
    every project switch would mean a round trip through Resolume.

    Both known locations are scanned rather than one: Arena 7 uses
    "Presets/Advanced Output", while resolume.com's own docs still document
    the Arena 5 "presets/screensetup" path. Guessing wrong would show an
    empty source list with nothing to explain it, and scanning a folder that
    doesn't exist costs nothing."""
    base = os.path.expanduser("~/Documents/Resolume Arena")
    return [
        os.path.join(base, "Presets", "Advanced Output"),
        os.path.join(base, "Presets", "screensetup"),
    ]


def list_screensetups(live_path):
    sources = [
        {
            "id": "",
            "name": "Resolume (live)",
            "path": live_path,
            "mtime": file_mtime(live_path),
        }
    ]
    seen = set()
    for directory in screensetup_presets_dirs():
        try:
            names = sorted(os.listdir(directory))
        except OSError:
            continue
        for name in names:
            if not name.lower().endswith(".xml") or name in seen:
                continue
            seen.add(name)
            path = os.path.join(directory, name)
            sources.append(
                {
                    "id": name,
                    "name": os.path.splitext(name)[0],
                    "path": path,
                    "mtime": file_mtime(path),
                }
            )
    return sources


def resolve_source(source_id, live_path):
    """Maps a source id from the client to a path. Empty id means the live
    Advanced Output. Anything else is taken as a *file name* inside one of
    the presets folders -- basename() so a crafted id can't walk out of
    them, even though this only ever listens on 127.0.0.1."""
    if not source_id:
        return live_path
    safe = os.path.basename(str(source_id))
    if not safe.lower().endswith(".xml"):
        return None
    for directory in screensetup_presets_dirs():
        path = os.path.join(directory, safe)
        if os.path.exists(path):
            return path
    return None


def resolve_geometry_path(path, _depth=0):
    """The file that actually holds the slice geometry for `path`.

    Loading a *named* screen setup in Arena collapses
    Preferences/AdvancedOutput.xml to a ~220-byte pointer:

        <ScreenSetup name="ScreenSetup" presetFile="Test slices">
          <versionInfo .../>
        </ScreenSetup>

    No <screens>, no geometry -- that now lives in the preset file. Only
    followed when this file has nothing of its own, so an unsaved, edited
    setup (which does carry <screens>) still wins over a stale preset name.
    """
    if _depth > 1:
        return path
    try:
        tree = ET.parse(path)
    except (ET.ParseError, OSError):
        return path

    root = tree.getroot()
    setup_el = root if root.tag == "ScreenSetup" else root.find(".//ScreenSetup")
    if setup_el is None:
        return path
    if setup_el.find("screens") is not None:
        return path

    preset_name = setup_el.get("presetFile")
    if not preset_name:
        return path
    for directory in screensetup_presets_dirs():
        candidate = os.path.join(directory, preset_name + ".xml")
        if os.path.exists(candidate):
            return resolve_geometry_path(candidate, _depth + 1)
    return path


def read_rect_vertices(rect_el):
    """The 4 <v> vertices of an InputRect/OutputRect, in the order Resolume
    stores them. Kept in original order rather than collapsed to a bounding
    box: these quads are genuinely rotated on a real rig, and the pixelmap
    draws them rotated."""
    xs, ys = [], []
    for v_el in rect_el.findall("v"):
        if len(xs) >= 4:
            break
        try:
            x = float(v_el.get("x"))
            y = float(v_el.get("y"))
        except (TypeError, ValueError):
            continue
        xs.append(x)
        ys.append(y)
    return xs, ys


def parse_screensetup(path, out_comp_size=None):
    """Mirrors Chaser/src/ScreenSetupParser.cpp's tag walk
    (ScreenSetup > screens > Screen > layers > Slice > InputRect > v) --
    an independent Python re-implementation (different language/process),
    not shared code. Never raises: any failure yields an empty list."""
    slices = []
    path = resolve_geometry_path(path)
    try:
        tree = ET.parse(path)
    except (ET.ParseError, OSError):
        return slices

    # Two shapes to cope with, and they are NOT the same file format:
    #
    #   Preferences/AdvancedOutput.xml   <ScreenSetup> ... <screens>
    #   a saved screen setup preset      <XmlState><ScreenSetup> ... <screens>
    #
    # Resolume wraps presets in an <XmlState name="..."> envelope, so looking
    # for <screens> directly under the root silently found nothing and the
    # preset looked like an empty setup. Search for the ScreenSetup element
    # wherever it is rather than assuming a depth.
    root = tree.getroot()
    setup_el = root if root.tag == "ScreenSetup" else root.find(".//ScreenSetup")
    if setup_el is None:
        setup_el = root

    if out_comp_size is not None:
        size_el = setup_el.find("CurrentCompositionTextureSize")
        if size_el is not None:
            try:
                out_comp_size["width"] = float(size_el.get("width") or 0)
                out_comp_size["height"] = float(size_el.get("height") or 0)
            except (TypeError, ValueError):
                pass

    screens_el = setup_el.find("screens")
    if screens_el is None:
        return slices

    for screen_el in screens_el.findall("Screen"):
        screen_name = screen_el.get("name", "")
        layers_el = screen_el.find("layers")
        if layers_el is None:
            continue

        # The screen's own output resolution, for the Output pixelmap's
        # canvas size. Composition size is the right canvas for the Input
        # map; the output can be a completely different resolution.
        screen_w, screen_h = 0.0, 0.0
        device_el = screen_el.find("OutputDevice")
        if device_el is not None:
            for child in device_el:
                try:
                    screen_w = float(child.get("width") or 0)
                    screen_h = float(child.get("height") or 0)
                except (TypeError, ValueError):
                    screen_w, screen_h = 0.0, 0.0
                if screen_w or screen_h:
                    break

        for slice_el in layers_el.findall("Slice"):
            rect_el = slice_el.find("InputRect")
            if rect_el is None:
                continue

            # InputRect can be genuinely rotated on a real rig (non-zero
            # `orientation`, non-axis-aligned vertices) -- keep the 4
            # vertices in original order (mirrors ScreenSetupParser.cpp),
            # not just an axis-aligned bounding box, so the UI can draw and
            # hit-test the real rotated shape.
            xs, ys = read_rect_vertices(rect_el)
            if len(xs) < 3:
                continue

            min_x, max_x = min(xs), max(xs)
            min_y, max_y = min(ys), max(ys)

            if len(xs) == 4:
                vertices = list(zip(xs, ys))
            else:
                # Exactly 3 valid vertices: can't trust a rotated quad
                # reconstructed from 3 points, degrade to the axis-aligned
                # bounding box as the 4 corners instead of guessing.
                vertices = [
                    (min_x, min_y),
                    (max_x, min_y),
                    (max_x, max_y),
                    (min_x, max_y),
                ]

            slice_name = "Slice"
            params_el = slice_el.find("Params")
            if params_el is not None:
                for param_el in params_el.findall("Param"):
                    if param_el.get("name") == "Name":
                        value = param_el.get("value")
                        if value:
                            slice_name = value
                        break

            # OutputRect is the same shape on the physical-panel side. The
            # sequencing side never uses it (see ScreenSetupParser.h), but
            # the pixelmap's Output view is exactly a drawing of it.
            output_vertices = []
            out_el = slice_el.find("OutputRect")
            if out_el is not None:
                oxs, oys = read_rect_vertices(out_el)
                if len(oxs) == 4:
                    output_vertices = list(zip(oxs, oys))

            slices.append(
                {
                    "screenName": screen_name,
                    "sliceName": slice_name,
                    "vertices": vertices,
                    "outputVertices": output_vertices,
                    "screenWidth": screen_w,
                    "screenHeight": screen_h,
                    "minX": min_x,
                    "minY": min_y,
                    "maxX": max_x,
                    "maxY": max_y,
                }
            )

    return slices


def file_mtime(path):
    """Lets the UI notice that Arena rewrote its Advanced Output and nudge
    you to hit Refresh, without re-parsing the XML on every poll."""
    try:
        return os.path.getmtime(path)
    except OSError:
        return 0.0


def load_sequences(path):
    if not os.path.exists(path):
        return {"sequences": [], "hiddenSlices": []}
    try:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, json.JSONDecodeError):
        return {"sequences": [], "hiddenSlices": []}
    if not isinstance(data, dict) or not isinstance(data.get("sequences"), list):
        return {"sequences": [], "hiddenSlices": []}
    # hiddenSlices is optional and was added later; normalise it so the UI
    # and the plugins can both assume the key exists.
    if not isinstance(data.get("hiddenSlices"), list):
        data["hiddenSlices"] = []
    return data


# Ena kljucavnica za vse zapise in za preimenovanje pokvarjene datoteke.
# ThreadingHTTPServer obdela vsako zahtevo v svoji niti, zato lahko dve
# shranjevanji (debounce in eksplicitno, ali beacon ob zapiranju) tecejo
# hkrati. POST /api/state jo drzi cez celoten beri-spremeni-zapisi (oba
# zapisa ene shranitve skupaj) in med tem klice save_json in
# preserve_corrupt_projects, ki jo vzameta tudi sama; zato RLock.
_write_lock = threading.RLock()

# Zasilne seje: zeton -> sha256 vsebine, ki jo je ta seja nazadnje zapisala v
# datoteko projektov. Zig v datoteki sam ne zadosca: ce uporabnik prilepi
# svoje projekte v zigosano datoteko, medtem ko je urejevalnik se odprt, zig
# ostane, in naslednje shranjevanje bi prepisalo njegovo zdruzitev. Samo v
# pomnilniku: po ponovnem zagonu streznika zasilna seja ne more vec dokazati,
# da je datoteka njena, in je zavrnjena (varneje kot prepisati).
_emergency_writes = {}


def emergency_write_allowed(path, token):
    """Ali sme zasilna seja z zetonom `token` pisati v datoteko projektov.

    Vrne (odlocitev, razlog), odlocitev je "ok", "unreadable" ali "refused".
    "ok" samo, ce datoteke ni ali ce je njena vsebina bajt za bajtom tista,
    ki jo je ta seja nazadnje zapisala (sha256 v _emergency_writes; ta
    vsebina nosi tudi zig emergencySession). "refused" (trajno) za veljavno
    tujo datoteko (obnovljena, popravljena, rocna zdruzitev v zigosani
    datoteki), pokvarjeno (npr. urejevalnik je shranil napol natipkan JSON
    med rocnim zdruzevanjem) in za datoteko po ponovnem zagonu streznika
    (zeton nima vnosa). "unreadable" (OSError) je pogosto prehodno (zaklep,
    trenutna tezava z dovoljenji): klicatelj ne pise, a odjemalec lahko
    poskusi znova. Datoteka se prebere enkrat, da zgoscena vrednost in
    odlocitev veljata za iste bajte."""
    try:
        with open(path, "rb") as f:
            raw = f.read()
    except FileNotFoundError:
        return "ok", "missing"
    except OSError as exc:
        return "unreadable", f"{type(exc).__name__}: {exc}"
    expected = _emergency_writes.get(token)
    if expected is None:
        return "refused", "this session has not written the file (unknown token, e.g. after a server restart)"
    if hashlib.sha256(raw).hexdigest() != expected:
        return "refused", "content differs from what this session last wrote"
    return "ok", "ours"


def save_json(path, data):
    # Atomic write (temp file + os.replace) so the FFGL plugin, which
    # polls ChaserSequences.json's mtime every frame, never reads a
    # half-written file mid-save.
    #
    # Vrne natanko zapisane bajte. Zasilna seja si zapomni njihov sha256;
    # branje datoteke nazaj po os.replace bi lahko ujelo tuj zapis, ki je
    # pristal vmes, in ga razglasilo za svojega.
    #
    # Zacasna datoteka je unikatna (mkstemp v isti mapi, da os.replace ostane
    # atomaren na istem disku): prej je bila vedno "<path>.tmp", in dve
    # hkratni shranjevanji sta pisali v isto datoteko. Ime se zacne s piko,
    # da ga plugini in server.py (filter na "ChaserSequences - *.json") ne
    # vidijo kot projekt.
    payload = json.dumps(data, indent=2).encode("utf-8")
    directory = os.path.dirname(path)
    os.makedirs(directory, exist_ok=True)
    with _write_lock:
        fd, tmp_path = tempfile.mkstemp(prefix="." + os.path.basename(path) + ".", suffix=".tmp", dir=directory)
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(payload)
            # mkstemp ustvari datoteko z 0600; obdrzimo dovoljenja, ki jih je
            # imela stara datoteka (ali obicajna 0644), da se ne spremenijo.
            try:
                mode = os.stat(path).st_mode & 0o777
            except OSError:
                mode = 0o644
            os.chmod(tmp_path, mode)
            os.replace(tmp_path, path)
        except BaseException:
            try:
                os.remove(tmp_path)
            except OSError:
                pass
            raise
    return payload


PROJECT_FILE_PREFIX = "ChaserSequences - "


def project_file_name(project_name):
    """File name a plugin's Project dropdown will show, minus the prefix.

    Project names are free text and can contain "/" or ":", so they can't go
    into a path as they are. Sanitised the same way the pixelmap export
    sanitises its file names."""
    safe = "".join("-" if c in '/\\:*?"<>|' else c for c in str(project_name)).strip()
    return PROJECT_FILE_PREFIX + (safe or "Project") + ".json"


def wanted_project_files(project_plugins):
    """{file name: payload} for every per-project file a save would write.

    Shared by write_per_project_sequences() and pending_plugin_files(), so
    "what Publish would write" and "what Publish did write" can never be
    computed two different ways."""
    wanted = {}
    if not isinstance(project_plugins, list):
        return wanted
    for entry in project_plugins:
        if not isinstance(entry, dict):
            continue
        name = entry.get("name")
        payload = entry.get("plugin")
        if not name or not isinstance(payload, dict):
            continue
        if not isinstance(payload.get("sequences"), list):
            continue
        if not isinstance(payload.get("hiddenSlices"), list):
            payload["hiddenSlices"] = []
        # Two projects whose names sanitise to the same file: first wins and
        # the second is skipped rather than silently overwriting it.
        wanted.setdefault(project_file_name(name), payload)
    return wanted


def clean_plugin_envelopes(raw):
    """The sampled curves every derived plugin file carries, or None.

    The editor sends them ONCE per save (`pluginEnvelopes`) and they are merged
    into ChaserSequences.json and every per-project file here, rather than the
    editor repeating ~2 KB per curve inside every project's payload: a dozen
    exposed projects would push the pagehide beacon past its 64 KB cap, and a
    refused beacon loses the last edit. Malformed entries are dropped here; the
    plugins' parser skips them too, but there is no reason to write them."""
    if not isinstance(raw, list):
        return None
    out = []
    for entry in raw:
        if not isinstance(entry, dict):
            continue
        name = entry.get("name")
        samples = entry.get("samples")
        if not isinstance(name, str) or not name or not isinstance(samples, list) or len(samples) < 2:
            continue
        if not all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in samples):
            continue
        out.append({"name": name, "samples": [min(1.0, max(0.0, float(v))) for v in samples]})
    return out


def merge_plugin_envelopes(plugin, project_plugins, envelopes):
    """Writes `envelopes` into the active payload and every per-project one,
    BEFORE anything is written or compared, so "what Publish would write"
    (pending) and "what it wrote" see the same files."""
    if envelopes is None:
        return
    if isinstance(plugin, dict):
        plugin["envelopes"] = envelopes
    if isinstance(project_plugins, list):
        for entry in project_plugins:
            if isinstance(entry, dict) and isinstance(entry.get("plugin"), dict):
                entry["plugin"]["envelopes"] = envelopes


def read_json_or_none(path):
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    except (OSError, json.JSONDecodeError):
        return None


def pending_plugin_files(sequences_path, plugin, project_plugins, prune=True):
    """File names whose content on disk differs from what a publish would
    write right now -- i.e. what Hold is holding back.

    Compared as parsed JSON, not as bytes or as an edit counter: undoing back
    to the published state then honestly reports nothing pending, and the
    answer survives a relaunch because it is read off the files themselves.

    prune=False (glej leftovers_protected): datoteke, ki jih objava ne bi
    pobrisala, tudi niso "pending", sicer bi Hold za vedno kazal zadrzano."""
    pending = []
    if read_json_or_none(sequences_path) != plugin:
        pending.append(os.path.basename(sequences_path))
    directory = os.path.dirname(sequences_path)
    wanted = wanted_project_files(project_plugins)
    for file_name, payload in wanted.items():
        if read_json_or_none(os.path.join(directory, file_name)) != payload:
            pending.append(file_name)
    # A file a publish would PRUNE (project deleted or unticked) is pending too.
    try:
        existing = os.listdir(directory) if prune else []
    except OSError:
        existing = []
    for file_name in sorted(existing):
        if file_name.startswith(PROJECT_FILE_PREFIX) and file_name.endswith(".json") and file_name not in wanted:
            pending.append(file_name)
    return pending


def write_per_project_sequences(sequences_path, project_plugins, healthy, prune=True):
    """One ChaserSequences file per project, so a plugin instance can be
    pointed at a project other than the one the editor happens to have open.

    The plugins stay dumb players of ONE flat sequence list -- these files
    have exactly the same shape as ChaserSequences.json. Only *which file* a
    plugin reads changes; SequenceFileParser.cpp is untouched, in all four
    copies. Teaching the parser about projects was considered and rejected
    for the reason already in Chaser/CLAUDE.md.

    ChaserSequences.json itself keeps meaning "whatever the editor has open",
    so every existing plugin instance goes on working with no change at all.

    Since 2026-12-08 the plugins no longer offer a Project choice (they all
    play ChaserSequences.json, the project open in the editor, as Hybrid
    Constructs' Chaser does), so the editor sends an empty list and this only
    prunes the per-project files older saves left behind. The writing path is
    kept so a client that still sends projects is not broken.

    `healthy` says whether this save came from a fully loaded editor. An EMPTY
    project_plugins is legitimate -- it means nothing is ticked -- but only if
    the save is otherwise sound. That distinction matters: a broken save must
    never turn into a delete (the editor destroyed real work exactly once, by
    writing an empty state over a real one).
    """
    if not isinstance(project_plugins, list) or not healthy:
        return

    directory = os.path.dirname(sequences_path)
    wanted = wanted_project_files(project_plugins)

    for file_name, payload in wanted.items():
        save_json(os.path.join(directory, file_name), payload)

    # Po obnovi iz pokvarjene datoteke projektov se nic ne brise (glej
    # leftovers_protected).
    if not prune:
        return

    # Drop files for projects that no longer exist. Safe because they are
    # purely derived from ChaserProjects.json -- deleting a project in the
    # editor is already an explicit, confirmed action, and leaving the file
    # behind would keep offering a dead project in every plugin's dropdown.
    try:
        existing = os.listdir(directory)
    except OSError:
        return
    for file_name in existing:
        if file_name.startswith(PROJECT_FILE_PREFIX) and file_name.endswith(".json") and file_name not in wanted:
            try:
                os.remove(os.path.join(directory, file_name))
            except OSError:
                pass


def read_projects_file(path):
    """Prebere datoteko projektov in pove, v kaksnem stanju je.

    Vrne (data, status, reason): status je "ok", "missing", "corrupt" ali
    "unreadable". Prej je load_projects vrnil None za oboje, manjkajoco in
    pokvarjeno datoteko, odjemalec pa je pokvarjeno "migriral" v en sam
    projekt Default in ga shranil cez -- vse ostale projekte je tiho izbrisal.

    Pokvarjena je SAMO vsebina (neveljaven JSON, neveljavni bajti, napacna
    oblika). OSError (ni dovoljenja, EIO, datoteka iz iCloud se ni prenesena)
    je "unreadable": datoteka je morda povsem v redu, zato se je ne sme
    preimenovati ne prepisati."""
    if not os.path.exists(path):
        return None, "missing", ""
    try:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        return None, "corrupt", f"{type(exc).__name__}: {exc}"
    except OSError as exc:
        return None, "unreadable", f"{type(exc).__name__}: {exc}"
    if not isinstance(data, dict) or not isinstance(data.get("projects"), list):
        return None, "corrupt", "not an object with a 'projects' list"
    return data, "ok", ""


def load_projects(path):
    """Returns None when there is no projects file yet, which is the signal
    for the client to migrate whatever is in ChaserSequences.json into a
    first project rather than starting empty.

    Pokvarjena datoteka vrne None prav tako, a klici, ki bi lahko pisali,
    morajo prej poklicati preserve_corrupt_projects(), da se datoteka ohrani
    (glej spodaj); tu se nic ne preimenuje."""
    data, _status, _reason = read_projects_file(path)
    return data


def corrupt_backups(path):
    """Varnostne kopije pokvarjene datoteke ("<ime>.corrupt-<cas>"), najnovejsa
    prva. Dokler datoteke projektov ni, pomenijo, da od okvare se ni bilo
    nobenega uspesnega shranjevanja -- in uporabnik mora to izvedeti tudi po
    ponovnem zagonu streznika."""
    directory = os.path.dirname(path) or "."
    prefix = os.path.basename(path) + ".corrupt-"
    try:
        names = [n for n in os.listdir(directory) if n.startswith(prefix)]
    except OSError:
        return []
    return [os.path.join(directory, n) for n in sorted(names, reverse=True)]


def leftovers_protected(projects_path):
    """Ali so stare "ChaserSequences - <ime>.json" zascitene pred brisanjem.

    Po okvari datoteke projektov so te datoteke morda edina preostala kopija
    sekvenc ostalih projektov. Brisanje (prune) zato pocaka, dokler ob
    datoteki projektov lezi katerakoli kopija "<ime>.corrupt-*": ko jo
    uporabnik izbrise ali premakne, je to njegova potrditev, da je obnovil,
    kar je potreboval. Brez stanja v pomnilniku, zato velja tudi cez
    ponovne zagone."""
    return bool(corrupt_backups(projects_path))


def preserve_corrupt_projects(path):
    """Ce je datoteka projektov pokvarjena, jo preimenuje v
    "<ime>.corrupt-<YYYYmmdd-HHMMSS>" (nic se ne izbrise) in vrne
    {"backup": ..., "reason": ...}. Sicer vrne None.

    Preimenuje se zato, da nobeno samodejno shranjevanje ne more vec pisati
    cez uporabnikove podatke: kar je bilo v datoteki, ostane v kopiji."""
    with _write_lock:
        _data, status, reason = read_projects_file(path)
        if status != "corrupt":
            return None
        stamp = time.strftime("%Y%m%d-%H%M%S")
        backup = f"{path}.corrupt-{stamp}"
        n = 1
        while os.path.exists(backup):
            n += 1
            backup = f"{path}.corrupt-{stamp}-{n}"
        try:
            os.replace(path, backup)
        except OSError as exc:
            print(f"Chaser editor: projects file {path} is CORRUPT ({reason}) and could not be renamed: {exc}", file=sys.stderr)
            return {"kind": "renameFailed", "backup": "", "reason": reason, "renameError": str(exc)}
        print(f"Chaser editor: projects file {path} is CORRUPT ({reason}); kept as {backup}", file=sys.stderr)
        return {"kind": "corrupt", "backup": backup, "reason": reason}


def projects_problem(path):
    """Za GET /api/state: ali mora odjemalec pokazati opozorilo o pokvarjeni
    datoteki. Pokvarjeno datoteko najprej ohrani (preimenuje), nato porocilo
    o najnovejsi kopiji, dokler nova datoteka projektov se ne obstaja.
    Neberljive datoteke se ne dotakne. "kind" je "unreadable",
    "renameFailed" ali "corrupt"."""
    _data, status, reason = read_projects_file(path)
    if status == "unreadable":
        print(f"Chaser editor: projects file {path} is UNREADABLE ({reason}); not touching it, saving is refused", file=sys.stderr)
        return {"kind": "unreadable", "backup": "", "reason": reason}
    preserved = preserve_corrupt_projects(path)
    if preserved:
        return preserved
    if os.path.exists(path):
        return None
    backups = corrupt_backups(path)
    if backups:
        return {"kind": "corrupt", "backup": backups[0], "reason": "an earlier start found the projects file corrupt"}
    return None


def make_handler(screensetup_path, sequences_path, projects_path):
    class Handler(BaseHTTPRequestHandler):
        def _send_json(self, obj, status=200):
            body = json.dumps(obj).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _send_static(self, filename, content_type):
            full_path = os.path.join(STATIC_DIR, filename)
            try:
                with open(full_path, "rb") as f:
                    body = f.read()
            except OSError:
                self.send_response(404)
                self.end_headers()
                return
            if filename == "index.html":
                body = version_asset_urls(body)
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            # The page is edited in place and served per request, so a cached
            # copy is always potentially stale -- and WKWebView keeps its disk
            # cache across app launches, which made a fresh launch show
            # yesterday's editor with no way to tell. Never cache.
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            parsed = urlparse(self.path)
            path = parsed.path
            query = parse_qs(parsed.query)
            source_id = query.get("source", [""])[0]

            static = resolve_static(path) if not path.startswith("/api/") else None
            if static:
                self._send_static(static[0], static[1])
            elif path == "/api/asset":
                # Serves a logo back to the canvas. Basename only, and the
                # extension whitelist keeps this from turning into a
                # read-anything endpoint.
                name = os.path.basename(query.get("name", [""])[0])
                ext = os.path.splitext(name)[1].lower()
                if not name or ext not in (".png", ".jpg", ".jpeg"):
                    self.send_response(404)
                    self.end_headers()
                    return
                full = os.path.join(assets_dir(), name)
                try:
                    with open(full, "rb") as f:
                        body = f.read()
                except OSError:
                    self.send_response(404)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", "image/png" if ext == ".png" else "image/jpeg")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif path == "/api/screensetups":
                self._send_json({"sources": list_screensetups(screensetup_path)})
            elif path == "/api/slices":
                # Either the live Advanced Output or a saved screen setup
                # preset. Each project keeps its own snapshot of the result,
                # so the editor still works on a project whose setup isn't
                # the one currently loaded in Arena.
                resolved = resolve_source(source_id, screensetup_path)
                if resolved is None:
                    self._send_json({"error": "unknown source", "slices": []}, status=404)
                    return
                # Report the mtime of the file the geometry really came
                # from: when this is the live output pointing at a saved
                # preset, editing that preset is the only thing that moves,
                # and watching the pointer would never show a change.
                comp = {}
                slices = parse_screensetup(resolved, comp)
                self._send_json(
                    {
                        "slices": slices,
                        "compWidth": comp.get("width", 0.0),
                        "compHeight": comp.get("height", 0.0),
                        "path": resolve_geometry_path(resolved),
                        "mtime": file_mtime(resolve_geometry_path(resolved)),
                    }
                )
            elif path == "/api/ping":
                # Deliberately the cheapest endpoint here: the UI polls it
                # every few seconds only to light up the "output changed"
                # dot, so it must not parse XML or read JSON.
                resolved = resolve_source(source_id, screensetup_path)
                self._send_json(
                    {"screensetupMtime": file_mtime(resolve_geometry_path(resolved)) if resolved else 0.0}
                )
            elif path == "/api/status":
                # The Monitor: what every live plugin instance says it is
                # playing. Read-only, polled every 500 ms while the editor is
                # visible. `liveGeometry` is the file the live Advanced Output
                # really reads, so the page can tell an instance on a
                # different screen setup from one on the project's own.
                live, idle = read_live_status()
                self._send_json(
                    {
                        "instances": live,
                        "idle": idle,
                        "now": time.time(),
                        "liveGeometry": live_geometry_path(screensetup_path),
                    }
                )
            elif path == "/api/sequences":
                self._send_json(load_sequences(sequences_path))
            elif path == "/api/state":
                # Najprej ohrani pokvarjeno datoteko (preimenuj), sele nato
                # beri: tako je "projects" null za pokvarjeno datoteko, a
                # "projectsCorrupt" odjemalcu pove, da to NI prvi zagon.
                with _write_lock:
                    problem = projects_problem(projects_path)
                    loaded = load_projects(projects_path)
                self._send_json(
                    {
                        "projects": loaded,
                        # Ni null samo, ko je z datoteko projektov kaj
                        # narobe: {kind, backup, reason}. Odjemalec takrat
                        # glasno opozori in ne shrani sam od sebe.
                        "projectsCorrupt": problem,
                        # Only meaningful when "projects" is null: the client
                        # migrates this into a first project so an existing
                        # ChaserSequences.json is never left behind.
                        "legacy": load_sequences(sequences_path),
                        "screensetupPath": screensetup_path,
                        "screensetupMtime": file_mtime(screensetup_path),
                        "sources": list_screensetups(screensetup_path),
                    }
                )
            else:
                self.send_response(404)
                self.end_headers()

        def do_POST(self):
            path = urlparse(self.path).path
            if path not in ("/api/sequences", "/api/state", "/api/asset", "/api/pixelmap", "/api/pixelmap/check"):
                self.send_response(404)
                self.end_headers()
                return

            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length)
            try:
                data = json.loads(raw.decode("utf-8"))
            except (json.JSONDecodeError, UnicodeDecodeError):
                self._send_json({"error": "invalid JSON"}, status=400)
                return
            if not isinstance(data, dict):
                self._send_json({"error": "expected an object"}, status=400)
                return

            if path == "/api/pixelmap/check":
                # The export dialog asks this before writing: which of these
                # files already exist, and the next free version number.
                # Writes nothing. A POST only because the name list is a body,
                # and a folder path has no business in a URL.
                names = data.get("names")
                if not isinstance(names, list) or not names:
                    self._send_json({"error": "expected {folder, names: [...]}"}, status=400)
                    return
                result = pixelmap_export_check(data.get("folder") or "", names)
                if result is None:
                    self._send_json({"error": "only .png base names"}, status=400)
                    return
                self._send_json(result)
                return

            if path in ("/api/asset", "/api/pixelmap"):
                # Both take {name, dataUrl}. The browser can't write files,
                # and in the WKWebView app a <a download> would need a
                # download delegate -- handing the bytes to the server that
                # already owns these folders sidesteps both.
                name = os.path.basename(str(data.get("name", "")))
                data_url = str(data.get("dataUrl", ""))
                if not name or "," not in data_url:
                    self._send_json({"error": "expected {name, dataUrl}"}, status=400)
                    return
                if os.path.splitext(name)[1].lower() not in (".png", ".jpg", ".jpeg"):
                    self._send_json({"error": "only .png/.jpg"}, status=400)
                    return
                try:
                    raw = base64.b64decode(data_url.split(",", 1)[1])
                except (ValueError, binascii.Error):
                    self._send_json({"error": "bad data URL"}, status=400)
                    return

                target_dir = assets_dir() if path == "/api/asset" else str(data.get("folder") or default_pixelmap_dir())
                target_dir = os.path.expanduser(target_dir)
                try:
                    os.makedirs(target_dir, exist_ok=True)
                    full = os.path.join(target_dir, name)
                    with open(full, "wb") as f:
                        f.write(raw)
                except OSError as exc:
                    self._send_json({"error": str(exc)}, status=500)
                    return
                self._send_json({"ok": True, "path": full})
                return

            if path == "/api/sequences":
                if not isinstance(data.get("sequences"), list):
                    self._send_json({"error": "expected {sequences: [...]}"}, status=400)
                    return
                if not isinstance(data.get("hiddenSlices"), list):
                    data["hiddenSlices"] = []
                save_json(sequences_path, data)
                self._send_json({"ok": True})
                return

            # /api/state -- the editor's own save. Writes both files, and
            # writes the editor's file FIRST: if the process dies between the
            # two, the user's authored work is on disk and only the derived
            # plugin file is stale, which the next save fixes. The other
            # order could lose work.
            projects = data.get("projects")
            plugin = data.get("plugin")
            if not isinstance(projects, list) or not isinstance(plugin, dict):
                self._send_json({"error": "expected {projects: [...], plugin: {...}}"}, status=400)
                return
            if not isinstance(plugin.get("sequences"), list):
                self._send_json({"error": "plugin.sequences must be a list"}, status=400)
                return
            if not isinstance(plugin.get("hiddenSlices"), list):
                plugin["hiddenSlices"] = []

            # Celoten beri-spremeni-zapisi pod eno kljucavnico: oba zapisa ene
            # shranitve (datoteka projektov in ChaserSequences.json) se tako
            # ne prepleteta z drugo hkratno shranitvijo.
            with _write_lock:
                reply, status = self._save_state_locked(data, projects, plugin)
            self._send_json(reply, status=status)

        def _save_state_locked(self, data, projects, plugin):
            """Telo POST /api/state; klicatelj drzi _write_lock. Vrne
            (odgovor, HTTP status)."""
            # Druga kljucavnica za zasilno sejo (odjemalec je ob nalaganju dobil
            # pokvarjeno/neberljivo datoteko in kaze zasilni "Default"). Taka
            # seja poslje svoj zeton. Datoteko, ki jo je ta seja ustvarila,
            # server oznaci z istim zetonom, zato jo sme pisati naprej; veljavna
            # datoteka BREZ tega zetona pa je prava, ki jo je uporabnik medtem
            # vrnil (popravil, prenesel iz iCloud, popravil dovoljenja), in
            # zasilno stanje je ne sme prepisati. Zeton v datoteki (ne zastavica,
            # ki jo odjemalec neha posiljati) zdrzi tudi hkratna shranjevanja.
            # Poleg ziga mora biti vsebina natanko tista, ki jo je ta seja
            # nazadnje zapisala (_emergency_writes), sicer jo je nekdo medtem
            # spremenil -- tudi rocna zdruzitev v zigosani datoteki.
            #
            # Preverja se PRED vsem drugim in velja za vsako stanje datoteke:
            # tudi pokvarjeno datoteko zasilna seja zavrne in je ne
            # preimenuje. Sicer bi napol shranjen JSON med rocnim
            # zdruzevanjem v zigosani datoteki koncal kot .corrupt-* kopija,
            # zasilni "Default" pa bi bil zapisan namesto njega. Neberljiva
            # datoteka dobi obicajni 409 "unreadable" (nic se ne zapise ne
            # preimenuje), ker je to pogosto prehodno in odjemalec sme
            # poskusiti znova; trajna zavrnitev bi bila prestroga.
            token = data.get("emergencyToken")
            token = token if isinstance(token, str) and token else ""
            if token:
                verdict, why = emergency_write_allowed(projects_path, token)
                if verdict == "unreadable":
                    return {
                        "error": f"ChaserProjects.json exists but cannot be read ({why}); not overwriting it",
                        "projectsCorrupt": {"kind": "unreadable", "backup": "", "reason": why},
                    }, 409
                if verdict != "ok":
                    print(f"Chaser editor: refusing an emergency-session save: {projects_path} was changed outside this session ({why})", file=sys.stderr)
                    return {
                        "error": "ChaserProjects.json was changed outside this emergency session (restored, repaired, "
                        "or saved by another editor window); reload the editor",
                        # Odjemalec po tem neha poskusati (trajna zavrnitev).
                        "refused": "emergency",
                    }, 409

            # Neberljiva datoteka (dovoljenja, EIO, iCloud) je morda povsem v
            # redu: ne preimenujemo je in ne pisemo cez njo.
            _existing, file_status, file_reason = read_projects_file(projects_path)
            if file_status == "unreadable":
                problem = {"kind": "unreadable", "backup": "", "reason": file_reason}
                return {
                    "error": f"ChaserProjects.json exists but cannot be read ({file_reason}); not overwriting it",
                    "projectsCorrupt": problem,
                }, 409

            # Datoteka se je pokvarila, medtem ko je bil urejevalnik odprt (ali
            # jo je pokvaril kdo drug): pred pisanjem jo ohrani kot kopijo.
            # Stanje v urejevalniku je novejse od tistega na disku, zato se
            # shranjevanje nadaljuje, a nic ni tiho prepisano. Ce preimenovanje
            # ne uspe, se NE pise: sicer bi prepisali edino kopijo.
            # Zasilna seja nikoli ne preimenuje: njena datoteka je tu ze
            # preverjena (manjka ali je bajt za bajtom njena).
            preserved = None if token else preserve_corrupt_projects(projects_path)
            if preserved and not preserved.get("backup"):
                return {
                    "error": "ChaserProjects.json is corrupt and could not be renamed to a backup "
                    f"({preserved.get('renameError', '')}); not overwriting it",
                    "projectsCorrupt": preserved,
                }, 409

            # Refuse to write an empty project list over a real one. The editor
            # never legitimately has zero projects -- it always loads or
            # migrates at least one, and deleting the last is refused -- so an
            # empty list means the client is in a broken state. It already
            # destroyed the user's work exactly once that way (see
            # Chaser/CLAUDE.md); the client now guards it too, and this is the
            # second lock on the same door, because the cost of being wrong
            # here is somebody's whole show.
            if not projects and load_projects(projects_path):
                return {"error": "refusing to overwrite existing projects with an empty list"}, 409

            # Live / Hold. `publish` false = Hold: the editor's own file is
            # written (nothing typed is ever lost) but the files Resolume
            # plays are left exactly as they are. ABSENT means publish, so a
            # client that predates Hold -- or a page left open across an
            # upgrade -- behaves exactly as it always did.
            publish = data.get("publish", True) is not False
            plugin_mode = data.get("pluginMode") if data.get("pluginMode") in ("live", "hold") else "live"
            active_project = data.get("activeProject", "")

            # Which project ChaserSequences.json actually holds. In Hold the
            # editor can switch project without repointing the plugins, so
            # "the project open in the editor" and "the project Resolume's
            # Active (editor) entry plays" can differ, and only this file can
            # remember the second across a relaunch.
            previous = load_projects(projects_path) or {}
            published_project = active_project if publish else previous.get("publishedProject", active_project)

            # Envelopes are global (shared by every project), so they sit at
            # the top level of the editor's file. A save that does not carry
            # the key keeps what is on disk rather than dropping it: only an
            # explicit list -- empty included, the user may delete them all --
            # replaces it.
            envelopes = data.get("envelopes")
            if not isinstance(envelopes, list):
                envelopes = previous.get("envelopes") if isinstance(previous.get("envelopes"), list) else None
            merge_plugin_envelopes(plugin, data.get("projectPlugins"), clean_plugin_envelopes(data.get("pluginEnvelopes")))

            editor_file = {
                "activeProject": active_project,
                "pluginMode": plugin_mode,
                "publishedProject": published_project,
                "projects": projects,
            }
            if envelopes is not None:
                editor_file["envelopes"] = envelopes
            # Oznaka "to datoteko je ustvarila ta zasilna seja" (glej zgoraj).
            # Normalna seja je ne poslje, zato prvo shranjevanje po ponovnem
            # nalaganju oznako odstrani.
            if token:
                editor_file["emergencySession"] = token
            written = save_json(projects_path, editor_file)
            if token:
                # Zgoscena vrednost natanko zapisanih bajtov, ne branja nazaj:
                # tuj zapis tik po os.replace sicer ne bi postal "nas".
                _emergency_writes[token] = hashlib.sha256(written).hexdigest()
            # Po obnovi iz pokvarjene datoteke stare datoteke po projektih
            # ostanejo, dokler ob njej lezi kopija .corrupt-* (glej
            # leftovers_protected), in niso "pending".
            prune = not leftovers_protected(projects_path)
            if publish:
                save_json(sequences_path, plugin)
                # A non-empty project list is the "this save came from a loaded
                # editor" signal; the per-project list itself may legitimately be
                # empty when nothing is ticked for the plugins.
                write_per_project_sequences(sequences_path, data.get("projectPlugins"), healthy=bool(projects), prune=prune)
            return (
                {
                    "ok": True,
                    # Says this server stores envelopes. A page newer than the
                    # server process (static/ is served per request) checks
                    # it, because an older server would silently drop them.
                    "envelopes": True,
                    "published": publish,
                    "publishedProject": published_project,
                    "pending": pending_plugin_files(sequences_path, plugin, data.get("projectPlugins"), prune=prune),
                    # Ni null, ce je bila datoteka na disku pokvarjena in je
                    # bila pred tem zapisom ohranjena kot kopija.
                    "projectsCorrupt": preserved,
                },
                200,
            )

        def log_message(self, fmt, *args):
            pass  # keep the console quiet -- this is a local dev tool

    return Handler


def main():
    parser = argparse.ArgumentParser(description="Chaser Sequence Editor -- lightweight local web tool")
    parser.add_argument("--screensetup", default=default_screensetup_path(), help="Path to Resolume's AdvancedOutput.xml")
    parser.add_argument("--sequences", default=default_sequences_path(), help="Path to ChaserSequences.json (the plugins read this)")
    parser.add_argument("--projects", default=default_projects_path(), help="Path to ChaserProjects.json (the editor's own file)")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()

    ensure_status_dir()
    handler = make_handler(args.screensetup, args.sequences, args.projects)
    httpd = ThreadingHTTPServer(("127.0.0.1", args.port), handler)

    print(f"Chaser Sequence Editor: http://localhost:{args.port}")
    print(f"  Screensetup: {args.screensetup}")
    print(f"  Sequences:   {args.sequences}")
    print(f"  Projects:    {args.projects}")
    print("Press Ctrl+C to stop.")

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")
        sys.exit(0)


if __name__ == "__main__":
    main()
