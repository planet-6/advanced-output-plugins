# Chaser — native FFGL plugin for Resolume Arena (macOS)

A from-scratch, much simpler DIY reimplementation of the idea behind the
commercial [Chaser plugin by Hybrid Constructs](https://hybridconstructs.com/support/chaser/):
turn a wall of Resolume Advanced Output slices into a step-sequenced
chase/flicker light show. Built independently rather than bought because the
commercial tool (a full standalone desktop app with Canvas/Factory/
Envelopes/Views) is more than needed here.

This folder is a **standalone CMake project**, one of four independent
plugins in the parent repo (see `../CLAUDE.md` for the repo-level layout).
It shares only the repo-root FFGL SDK/tooling with its siblings
(`../SliceEdge/`, `../Bumper/`, `../Random/`), never source code — editing
one plugin cannot affect another. `../Bumper/` and `../Random/` are built
directly on top of this plugin's architecture (verbatim copies of
`ScreenSetupParser`/shader, see their own `CLAUDE.md`), so a bug fix here
likely needs to be applied there too. Unlike SliceEdge, Chaser has **no
internal clock at all** (no `SharedClock.h/.cpp` here) — see "Step is
externally driven" below for why that's no longer needed.

## Architecture history (don't re-propose these)

1. **v1, abandoned: "one instance per slice", manual Slot Index/Total
   Slots** — mirrored SliceEdge's "no live API exposes Advanced Output Slice
   geometry" precedent too literally. Built, tested, and rejected by the
   user for not matching the real product's workflow at all.
2. **Current: reads the real ScreenSetup XML straight from disk.** The "no
   API" conclusion only ever applied to a *live query API* — confirmed
   impossible for that reason (see `../SliceEdge/CLAUDE.md`). Reading the
   **saved preset file** Resolume itself continuously keeps up to date on
   disk (`~/Documents/Resolume Arena/Preferences/AdvancedOutput.xml`) is
   fully information-equivalent and was never actually impossible — this is
   exactly how the real Hybrid Constructs product works too (confirmed via
   its own docs: "File > New: Chaser will find the current Advanced Output
   setup file and load it in"). Adopted for good; don't propose reverting to
   manual per-instance Slot Index.
3. **v2→v3: replaced internal Speed/Reverse/Fade Time with an externally-
   driven Step param + Echoes/Sustain/Release.** v2 computed the current
   step from `GetSharedClockSeconds() * Speed`, i.e. its own internal clock
   — a leftover habit from SliceEdge, where that was needed for
   cross-instance phase-lock (many SliceEdge instances, one per slice).
   Chaser only ever has **one instance per wall**, so there was never
   actually a cross-instance sync problem to solve here. The user compared
   it directly against the real product's own panel (screenshot: Blend
   Mode/Opacity/Scaling/Sequence/Step/Echoes/Sustain/Release) and asked for
   `Step` to be a plain animatable parameter they drive via Resolume's own
   BPM Sync/Timeline/FFT — exactly how the real plugin works. Adopted for
   good: `Speed`, `Reverse`, and `Fade Time` are gone; don't re-add an
   internal clock to Chaser.
4. **Removed the `Screensetup Path` and `Sequence File Path` text params
   entirely** (they still resolve internally, just never as a user-facing
   param). The real product's own plugin panel has no such fields at all —
   its desktop app owns that connection invisibly. Exposing them as text
   params, even optional/empty-means-default ones, read to the user as
   "I must fill this in," the opposite of automatic — asked and confirmed
   after the user hit this confusion directly. `ResolveScreensetupPath`/
   `ResolveSequenceFilePath` now unconditionally return the one standard
   path; don't re-add an override param without being asked.
5. **Stripped to a pure sequence player with a flat panel.** The user
   compared the panel against the real product's side by side and asked for
   exactly its layout. Two changes:
   - **No `SetParamGroup` calls anywhere.** Groups render in Resolume as
     collapsed sections you must click open before any control is visible
     ("ne bo treba vedno klikati une dropdowne da se mi prikazejo
     nastavitve"). The real product's panel is one flat list. Don't
     reintroduce groups.
   - **Removed every param the real product doesn't have**: the whole
     algorithmic Pattern family (`Sequence Source`, `Pattern`, `Steps`,
     `Width`, `Random Seed`, `Custom Pattern`), plus `Screen Filter`,
     `Sort Direction`, `On Opacity`, `Off Opacity`. The complete visible
     set is now exactly `Project, Scaling, Pattern, Sequence, Step, Echoes,
     Sustain, Release, Envelope` — Blend Mode and Opacity come from Resolume
     itself. (`Pattern`, `Project` and `Envelope` were all added later; see
     their own sections.)
     Chaser is
     now purely a player for sequences authored in the editor app, which is
     what the real product is ("a basic player for the chases you've
     created in its namesake app"). With Pattern gone there is also no
     meaningful slice *order*, so slices are used in file order and the
     sort was dropped too.
   Filtering to a subset of slices is the one capability this lost; the
   real product does it with app-authored named "Views", which is the
   correct way to bring it back. **Built in Phase B — for `Random` only**
   (see "Envelope and View" below); Chaser and Bumper play sequences, which
   already say which slices light.

## What it does

**One Chaser instance now covers the WHOLE wall** (or a filtered subset),
not one slice. Place a single Chaser effect on your content layer; it reads
every real slice's name and rectangle from the XML and gates that layer's
opacity per-slice, per a step sequence. Two ways to define *which slices are
active on which step* (`Sequence Source`):

- **Pattern** (algorithmic, no extra tool needed): Forward/Backward/Bounce/
  Alternate/Random/All On/All Off/Custom, reusing `Sort Direction`
  (Horizontal/Vertical, sorts slices by their rect center) as the implicit
  slot order — replaces the old manual Slot Index/Total Slots entirely.
  `Custom Pattern` references real **slice names**, not indices, e.g.
  `"Slice 1 left,Desno|Slice 1"`.
- **Sequence File**: reads a JSON sequence authored visually in
  `Chaser/SequenceEditor/` (a small local web app — see below), auto-reloaded
  live whenever the file changes. `Sequence` itself is a **dynamically
  populated dropdown** (`SetParamElements` called again at runtime with
  `raiseEvent=true` whenever the file's sequence names change — see
  `UpdateSequenceDropdownIfChanged`), not a free-text field, mirroring the
  real product's own "each sequence shows up as a button/dropdown."

Both modes feed the exact same **Step is externally driven** playback engine
below — only the *source* of "is slice X active on step N" differs.

### Step is externally driven (no internal clock)

`Step` is a plain `FF_TYPE_STANDARD` param, like the real product's own Step
control: **you** (or Resolume's native BPM Sync/Timeline/FFT automation
bound to that parameter) decide which step is current — the plugin has no
Speed/clock of its own. Normalized `Step` (0..1) denormalizes each frame
against the *current* effective step count (`step * effectiveStepCount`,
wrapped), so animating Step through its full 0→1 range with BPM Sync plays
exactly one full pass through whatever sequence/pattern is active — however
many steps that has, without a fixed range to keep in sync.

`Echoes`/`Sustain`/`Release` reproduce the real product's fade envelope:
for each slice, look back up to `1 + Echoes` steps from the current one for
the most recent step where it was active; that hit's age (0 at the instant
of activation, 1 at the end of its `1+Echoes`-step window) is mapped through
Sustain (held at On Opacity) then a linear fade to Off Opacity by Release —
default `Sustain=0.2, Release=0.8, Echoes=0` reproduces the documented
real-product default ("100% for 20%, fade over the next 60%, off for the
last 20%"), and `Echoes > 0` stretches that same envelope shape across a
longer multi-step window, exactly matching "each step will remain visible
for N steps instead of 1."

## `Chaser/SequenceEditor/` — companion sequence-building web app

Built because typing slice names into a text field doesn't scale past a
handful of steps on a real ~80-slice wall, and the user explicitly asked for
"lahko videl layout in kaj poklikal" (see a real layout and click things).

- **Python standard library only** (`http.server`, `xml.etree.ElementTree`,
  `json`) — no `pip install`. `python3 Chaser/SequenceEditor/server.py` still
  works, but the normal way to start it is `chaser` / the app bundle — see
  "Launching the editor" below.
- Reads the same `AdvancedOutput.xml`, renders every real slice as a
  clickable rectangle scaled to fit a `<canvas>` (own independent Python
  re-implementation of the XML tag-walk in `src/ScreenSetupParser.cpp` —
  different language/process, deliberately not shared code).
- Click a slice to toggle it for the currently-selected step; step bar at
  the bottom (+/- to add/remove steps); sidebar list of the sequences you
  built, with create/rename/delete.
- Auto-saves (debounced ~300ms) via an **atomic** write (`.tmp` +
  `os.replace`), so the FFGL plugin — which polls `ChaserSequences.json`'s
  mtime every frame — never reads a half-written file mid-save.
  Since 2026-12-13 the temp file is **unique per write**
  (`tempfile.mkstemp`, `.<name>.<random>.tmp` in the same folder, the old
  file's permissions copied over) and every write holds one `_write_lock`:
  `ThreadingHTTPServer` runs requests in parallel threads, and two saves (the
  debounced one and an explicit one, or the unload beacon) used to write the
  same fixed `<path>.tmp` at once. `POST /api/state` holds the same lock
  (an `RLock`) across its whole read-modify-write
  (`Handler._save_state_locked`), so one save's `ChaserProjects.json` and
  `ChaserSequences.json` can never interleave with another save's.
- Fully decoupled from the FFGL plugin at runtime: no socket/IPC, the
  plugin only ever reads the JSON file from disk and works fine whether the
  server is running or not.
- **Fill/Stretch scaling used to be on that list** and exists since Phase D
  — but entirely in the plugins' shaders, not here: the editor has nothing to
  do with how a clip is mapped into a slice. See "Scaling: Mask / Fill /
  Stretch (Phase D)" below.
- **Factory, Envelopes and Views used to be on that list too** and are built
  since Phase B: the plugin side is "Envelope and View" below, the editor side
  "Editor: Phase B" at the end of this file.
- **Pixelmap export and lasso multi-select used to be on that list and are
  now built** — see "Pixelmap mode" below. They live entirely in the editor;
  no FFGL code was involved.

## Two files: projects (editor) vs. sequences (plugins)

The editor owns `ChaserProjects.json`; the plugins own `ChaserSequences.json`.
Both live next to `AdvancedOutput.xml`. The second is **derived** from the
first on every save and is the only one any C++ ever reads.

```
ChaserProjects.json          ChaserSequences.json  (old shape + 2 optional keys)
{ activeProject, projects:[  { sequences: [
  { name,                        {name, steps, generated:true} x8,  <- always first
    slices:[...snapshot...],     {name, steps} ...                  <- yours
    capturedAt, capturedMtime,  ],
    sequences:[...yours...],    hiddenSlices:[...],
    hiddenSlices:[...],         views:[...],       <- Phase B
    views:[...] } ],            envelopes:[...] }  <- Phase B (merged in by server.py)
  envelopes:[...] }   <- Phase B, global
```

**No FFGL code changed for any of this, and none needs to.**
`SequenceFileParser.cpp` already skips object keys it doesn't recognise
(`ParseSequenceObject`'s `else` branch, and the same at top level), so the
`"generated"` tag rides along invisibly in all three copies of the parser.
Resist any urge to teach the plugins about projects — the plugin staying a
dumb player of one flat list is what keeps this cheap.

### `saveState()` refuses to write a state that was never loaded

**This destroyed the user's real work once. Don't remove the guard.**

Chain of events, all three links necessary:

1. `pixelmap.js` and `inspector.js` were split out of `app.js`, and the
   server's static table was built at **import** time — so a server process
   that had been running since before the split 404'd both new scripts.
2. `newPixelmapState` was therefore undefined, `loadState()` threw partway
   through, and `state.projects` was left `[]`. The window looked merely
   *empty*: no projects, no slices, nothing to suggest a load failure.
3. The `+ New` handler begins with `await saveState()`. That wrote
   `{projects: []}` over `ChaserProjects.json` **and** the derived
   `ChaserSequences.json`. Three projects and every hand-built sequence,
   gone in one click. Both files went to 43 bytes.

Two fixes, both load-bearing:

- **`saveState()` is gated on `stateLoaded`**, which is set only after
  `loadState()` returns, plus a `state.projects.length === 0` check.
  `state.projects` is never legitimately empty — `loadState()` always
  produces at least one and deleting the last project is refused — so zero
  always means "not loaded". A failure has to stay a failure and must never
  turn itself into a destructive save. **Exactly the same class of bug as
  "Hide all" silently wiping the sequences** (see "Hidden slices" below);
  that is twice now, so treat any new write path with the same suspicion.
- **`init()` checks its dependencies first** (`missingDependency()`) and says
  so on screen and in an alert rather than dying inside `loadState()`.
- **The server refuses it too**, with a 409, when the incoming project list is
  empty and a non-empty one is already on disk. Found by testing the client
  guard: the client no longer sends it, but the server would still have taken
  it. Two locks on the same door, because the cost of being wrong is somebody's
  whole show.

**A corrupt `ChaserProjects.json` is no longer "first run" (2026-12-13).**
`load_projects()` used to return `None` for both a missing and a corrupt
file, and the client then "migrated" a single `Default` project out of
`ChaserSequences.json` and saved it straight over the file, silently wiping
every other project. Now:

- `read_projects_file()` tells `missing` / `ok` / `corrupt` / `unreadable`
  apart. **Corrupt** is the content only: broken JSON, bytes that are not
  UTF-8, or a value without a `projects` list. Any `OSError` (permission
  denied, EIO, an iCloud file in `~/Documents` not downloaded yet) is
  **unreadable**: the file may be perfectly fine, so it is never renamed, and
  `POST /api/state` answers 409 without writing anything.
- `preserve_corrupt_projects()` **renames** a corrupt file to
  `ChaserProjects.json.corrupt-<YYYYmmdd-HHMMSS>` (never deleted) and prints
  one line to stderr. `GET /api/state` calls it and returns
  `projectsCorrupt: {kind, backup, reason}`; `POST /api/state` calls it too
  before writing (a file that went corrupt while the editor was open is kept,
  then the editor's newer state is saved) and returns the same field. **If the
  rename fails** (`kind: "renameFailed"`, `backup: ""`) POST answers 409 and
  writes nothing, because writing would overwrite the only copy.
- `kind` is `corrupt`, `renameFailed` or `unreadable`; GET reports all three.
  While no new `ChaserProjects.json` exists, GET keeps reporting the newest
  `.corrupt-*` copy, so a reload or a server restart still warns.
- The client (`loadState()` / `init()`) still rebuilds a `Default` project
  from the plugin file as an emergency view, but **skips the startup save**
  and shows a blocking `uiAlert` whose text matches what actually happened.
  For `corrupt` it names the kept copy, and the new file is written on the
  user's first real edit. For `renameFailed` and `unreadable` it says the file
  was not changed and that saving is blocked; every save then fails loudly
  with the sticky "Not saved" chip. Restoring the other projects is manual:
  they are in the kept copy.
- **Two locks against the emergency state overwriting a real file.** The
  bug they close: after a GET that said `unreadable` or `renameFailed`, the
  client held the emergency `Default`, and once the file became readable again
  (iCloud download finished, permissions fixed, file repaired by hand as the
  alert suggests) the next debounced save or the unload beacon got a 200 and
  wrote `Default` over the real file.
  - **Client:** `saveAllowed()` is false while `projectsCorrupt.kind` is
    `unreadable` or `renameFailed` (`savingBlockedReason()`), which covers
    `saveState()` and the `pagehide` beacon. The sticky "Not saved" chip says
    saving is blocked, and the only way on is to reload the editor.
  - **Server:** an emergency session (any kind, plain `corrupt` included)
    sends a random `emergencyToken` with every POST. The server stamps it into
    the file it writes (`"emergencySession"`) and keeps `_emergency_writes`
    (token -> sha256 of the **exact bytes** `save_json` wrote; `save_json`
    serializes first and returns them, so an outside write landing right after
    `os.replace` can never become trusted the way a read-back could). A token
    stored in the file, rather than a flag the client stops sending after its
    first save, tells "the file this session created" apart from "a file the
    user restored", and holds up when several saves of one session are in
    flight at once. The first save after a reload (normal session, no token)
    drops the stamp.
  - **`emergency_write_allowed()` runs first, before anything else in the
    save, for every file state.** It reads the file once and allows the write
    only when the file is missing or hashes to the session's stored value
    (which implies the stamp). Everything else is refused: a real file put
    back (no stamp), a hand merge into the live stamped file (stamp kept,
    hash differs), a file that went corrupt mid-session (e.g. the user's
    editor saved half-typed JSON while merging into the stamped file), and
    any file after a server restart (the map is empty, so the session can no
    longer prove the file is its own; a token with no entry never passes).
  - **An emergency session never renames.** `preserve_corrupt_projects()` is
    only called for saves without a token; before, a corrupt file mid-session
    was kept as `.corrupt-*` and the emergency `Default` written over it.
  - **Unreadable stays retryable.** An `OSError` while reading (lock,
    permission glitch, iCloud) answers the ordinary 409 `unreadable`, with no
    write and no rename, not `refused: "emergency"`: it is often transient,
    and the client keeps retrying. Once the file is readable again the hash
    check decides: still ours -> 200, anything else -> refused.
  - Every such refusal is a 409 with `refused: "emergency"` and the text
    "ChaserProjects.json was changed outside this emergency session
    (restored, repaired, or saved by another editor window); reload the
    editor". The client then sets `emergencyRefused`, `savingBlockedReason()`
    reports it, and nothing is POSTed again (`pollLiveMtime`'s 5 s retry used
    to re-send the refused save forever, logging each time). The blocked path
    no longer sets `unsavedChanges` by itself, so switching to Live does not
    ask about unpublished changes that do not exist.
  - **Close the editor before repairing or restoring the projects file.** The
    alerts say so; an open emergency editor refuses to save over a file
    changed behind its back, and reloading picks the repaired file up.
- The warning line stays visible: `warnProjectsCorrupt()` sets
  `stickyProjectsWarning`, and `flashSaved()` keeps it in the status line
  (`... (Saved hh:mm:ss)`) until the page is reloaded.
- **Leftover `ChaserSequences - <name>.json` files are not pruned while any
  `ChaserProjects.json.corrupt-*` copy exists next to the projects file**
  (`leftovers_protected()`). After a corruption they may be the only other copy
  of the lost projects' sequences. The check reads the folder, not anything
  in memory, so it holds across sessions and restarts. **Deleting or moving
  every `.corrupt-*` copy resumes pruning**: that is the user's confirmation
  that they have recovered what they need, and the next save prunes as usual.
  Until then the leftovers simply stay; that is harmless, nothing reads them
  any more (the plugins only play `ChaserSequences.json`). While protected, those files
  are also left out of `pending`, so Hold does not show "edits held" forever.
- Tested against scratch copies only (`scratchpad/chaser_server/test_server.py`
  in that session): half-written JSON, wrong shape, reload after rename,
  save after rename, corrupt-while-open, unreadable file (chmod 000: not
  renamed, POST 409, file unchanged), rename failure (POST 409, file
  unchanged), unreadable -> readable and renameFailed -> repaired with the
  session token (409, real file intact), plain corrupt with three sequential
  and 4x10 concurrent emergency saves (all 200, file stamped), a restored
  file and a foreign token during an emergency session (409), leftovers kept across two server instances and absent from
  `pending` until the copy is removed, 8 threads x 50 concurrent `save_json`
  calls (no errors, no temp files left, mode 0644).

`scratchpad/pmtest/regress.js` runs the real `app.js` against a DOM stub with
`pixelmap.js` deliberately absent and asserts that no `/api/state` POST
happens, while the healthy path still saves all its projects. Against the
pre-fix code it reports `wrote projects=[]` — i.e. it reproduces the wipe.
Rebuild it before touching `saveState()`.

### Static files are resolved per request, not from a table

`resolve_static()` serves anything in `static/` with a whitelisted extension
(basename only, so nothing can walk out of the folder). It replaced a
hand-written `{path: filename}` dict, which was a trap: *editing* a file under
`static/` took effect on the next page reload, but *adding* one also needed
the Python process restarted, because the dict was built at import time. That
asymmetry is what caused the wipe above, and nothing in the UI could have
explained it. Adding a static file must never need a server restart again.

### Picking a project from inside the plugin

> **Superseded on 2026-12-08: the plugins no longer offer a project.** The
> `Project` control is hidden and ignored in all eleven plugins, every instance
> plays `ChaserSequences.json`, and the editor writes no per-project files any
> more (it prunes the old ones). Root `CLAUDE.md` → "The Project control is
> hidden" has why. The rest of this section is the history of what was there.

Asked for because several projects means several walls, and one composition
can have instances driving different ones. **The plugins still do not know
what a project is** — the rule in the box above stands. What changed is only
*which file* an instance reads.

The editor writes, on every save:

```
ChaserSequences.json              whichever project is open  (unchanged)
ChaserSequences - <name>.json     one per project, same shape exactly
```

Each plugin gets a `Project` dropdown whose entry 0 is **`Active (editor)`** =
plain `ChaserSequences.json`, i.e. precisely what every instance did before —
so an untouched dropdown changes nothing. `SequenceFileParser.cpp`'s actual
parser is untouched; the new helpers next to it (`ListSequenceProjects`,
`SequenceFilePathForProject`, `SequenceDirStamp`) only locate files, and they
live there because that file is already copied verbatim into all four plugins,
which keeps the per-plugin change down to one dropdown.

Details that matter:

- **The selection is stored by NAME, not index.** `selectedProjectName` is
  authoritative and `projectIndex` is re-derived whenever the list changes —
  same rule the Sequence dropdown already follows. Storing the index alone
  would silently repoint an instance at a *different wall* the moment a
  project was added above it alphabetically.
- **A project that disappears falls back to `Active (editor)`**, logged, not
  to whatever now sits at that index.
- **The list is gated on the Preferences directory's mtime**, which moves when
  a file is added or removed. Re-listing a directory every frame would be
  real per-frame I/O for something that changes twice a day.
- **`ResolveSequenceFilePath()` is no longer static.** The existing reload
  already reparses when the resolved path differs from the last one, so
  switching project takes effect within a frame with no new machinery.
- **Applied to all four plugins**, `Random` included: it reads this file only
  for `hiddenSlices`, but a hidden list belongs to a project, so without the
  dropdown it would hide the wrong slices on any project but the open one.
- **Deleting a project deletes its derived file.** Safe because it is derived
  from `ChaserProjects.json` and deleting a project is already an explicit,
  confirmed act — and leaving it would keep offering a dead project in every
  plugin's dropdown. `write_per_project_sequences()` refuses to prune on an
  *empty* project list, though: a save that arrives broken must not turn into
  a delete (see the `saveState()` note above for why that is not theoretical).
- **Project names are sanitised into file names** (`/ \ : * ? " < > |` → `-`),
  and a collision after sanitising skips rather than overwrites.

#### Only ticked projects are offered

Resolume draws an option parameter as a **row of segments while they fit** and
only falls back to a dropdown when they don't — `Pattern` (9 entries) renders
as a dropdown, `Project` (6) and `Scaling` (3) as segments, in the same panel.
The threshold isn't documented anywhere, and the 4–7 range is precisely where
the row becomes unreadable slivers. Reported by the user with a screenshot.

The fix is not to fight the layout but to keep the list short: each project has
an **`exposeToPlugins`** flag (the "Offer in the plugins' Project list" tick
in the editor's `⋯` project menu),
and only ticked projects get a `ChaserSequences - <name>.json`. An archive of
finished walls no longer clutters the panel, and the tick is fully reversible —
unticking deletes only the derived file, never the project.

- **Absent flag = exposed.** Projects saved before this existed behave exactly
  as they did; opting *out* is the new capability, so the default has to be the
  old behaviour.
- **Zero ticked is legitimate** and leaves the dropdown at just
  `Active (editor)`. That is why `write_per_project_sequences()` takes a
  separate `healthy` flag instead of treating "empty list" as "something broke"
  — the two look identical on the wire and mean opposite things.
- The project dropdown in the editor marks every project that is *not* offered
  with `(not in plugins)`, so the state of every project is visible without
  opening each one. (It used to prefix `◉`/`○`; a native `<option>` can't hold
  a pictogram and the glyphs meant nothing until you knew the code.) The tick
  itself lives in the `⋯` project menu as *Offer in the plugins' Project list*.

Alternatives considered and rejected: folding the project into the `Sequence`
dropdown with `AddElementSeparator()` groups (real SDK feature, but it makes
`Pattern` implicitly follow whatever project `Sequence` picked — a hidden
coupling between two controls), and a free-text project field (readable at any
count, but you have to know the name to type it).

**Parameter indices shifted again.** `Project` is index 0 in all four plugins,
so everything moved up one — an instance in an older composition comes back
one slot out of place and needs setting once. The user chose this over
appending `Project` to the bottom of the panel; it is the same trade already
made when `Pattern` was added.

### Projects

One project = one wall: its own **snapshot** of the slice layout, its own
sequences, its own hidden-slice list. Asked for because the user runs several
Arena compositions, each with a different Advanced Output.

The layout is snapshotted rather than read live precisely so you can work on
project B while Arena has project A loaded. Switching project rewrites
`ChaserSequences.json`, so Resolume follows immediately (mtime poll).

Note Arena's own model, which is why it works this way: the screen setup is
**global** (`Preferences/AdvancedOutput.xml`) and is *not* stored in the
`.avc` composition — verified by grepping real composition files for
`ScreenSetup`/`InputRect`: zero hits. So "which project am I on" is not
something Resolume can tell us; the editor has to hold it.

### `AdvancedOutput.xml` is not always the geometry — follow `presetFile`

**This one silently blinds every plugin, so read it before touching any XML
path handling.** The moment you load a *named* screen setup in Arena,
`Preferences/AdvancedOutput.xml` collapses from ~17 KB of slices to a
~220-byte pointer:

```xml
<ScreenSetup name="ScreenSetup" presetFile="Test slices">
  <versionInfo .../>
</ScreenSetup>
```

No `<screens>`, no geometry — that now lives in
`Presets/Advanced Output/Test slices.xml`. Everything reading the old
assumption ("AdvancedOutput.xml holds the slices") sees **zero slices**, which
in Resolume looks exactly like the plugin being broken. It was: found only
because the user saved their first screen setup preset and the editor said
"has no slices" for a setup that visibly had four.

Three shapes now have to be handled, in both the C++ and the Python parser:

| File | Root | Geometry |
|---|---|---|
| `Preferences/AdvancedOutput.xml`, unsaved setup | `<ScreenSetup>` | inline `<screens>` |
| `Preferences/AdvancedOutput.xml`, named setup loaded | `<ScreenSetup presetFile="…">` | **elsewhere** |
| `Presets/Advanced Output/<name>.xml` | `<XmlState><ScreenSetup>` | inline `<screens>` |

Rules both implementations follow:

- Find `ScreenSetup` **wherever it is** rather than assuming it's the root —
  presets wrap it in an `<XmlState name="…">` envelope.
- Follow `presetFile` **only when this file has no `<screens>` of its own.**
  An unsaved, edited setup carries real geometry and must win over a stale
  preset name still sitting in the attribute.
- `presetFile` has no extension and no path; append `.xml` and try both
  preset folders.
- One hop only. A preset file carries `<screens>`, so it can never send you
  round again, and both parsers cap the depth anyway.
- **`ParseScreenSetupXml` reports the file the geometry actually came from**
  (`outGeometryPath`), and the plugins mtime-gate on **that** file as well as
  on `AdvancedOutput.xml`. Editing a setup in Arena rewrites the *preset* and
  leaves the pointer untouched, so watching only the pointer means the
  reload never fires.
- **A `presetFile` that resolves in neither folder is logged with its reason**
  (Chaser, 2026-12-13): the parser still returns `true` with an empty list
  (0 slices -> pass-through, unchanged), but fills the optional
  `MissingPresetInfo` (preset name + the paths it tried), and Chaser logs
  `preset '<name>' (presetFile in ...) not found (or not valid XML) in <paths>
  -- 0 slices, the clip passes through unmasked` instead of a bare
  `loaded 0 slice(s)`. Chaser then checks those paths' mtimes at most once a
  second and reparses when one appears or changes, so saving the preset in
  Arena recovers without the pointer having to change. **The mtimes stored for
  the poll are taken BEFORE the parse** (when the same paths were already
  known); on the first parse, or when the preset name changes, every path
  gets a `min()` sentinel instead. Taking them after the parse lost the race
  where the preset appears or is finished while the parser is probing:
  the poll then never saw a change. With the sentinel, a path that already
  exists triggers exactly one more reparse; a still-missing one (also `min()`)
  triggers nothing. A screensetup file tinyxml2 cannot parse now logs
  `screensetup PARSE FAILED`, and a sequence file `SequenceFileParser` rejects
  logs `sequence file PARSE FAILED ... playing All Slices` instead of
  `loaded 0 sequence(s)`. All eleven copies of `ScreenSetupParser.cpp` carry
  the `MissingPresetInfo` parameter and are byte-identical again (the `.h`
  copies too, except for Bumper's and Random's two comment lines as before),
  and every slice plugin has the same preset poll.

`Bumper/` and `Random/` carry their own verbatim copies of
`ScreenSetupParser.{h,cpp}` and got the same fix plus the same
`lastGeometryPath`/`lastGeometryMTime` gating — all three were rebuilt
together. Any future fix here needs the same treatment.

### Slice sources

A project's `source` is either `""` (Resolume's live Advanced Output) or the
file name of a screen setup preset — the things Resolume writes when you use
the dropdown in the top left of the Advanced Output window. Pointing a
project at a saved preset is what removes the "load it in Arena first" step
entirely.

`screensetup_presets_dirs()` scans **both** `Presets/Advanced Output` (Arena
7, confirmed present on this machine) and `Presets/screensetup` (what
resolume.com's own docs still document, from Arena 5). Guessing one would
show an empty source list with nothing to explain it; scanning a folder that
doesn't exist costs nothing.

Naming a new project exactly like a saved setup binds it to that setup on
creation — the user asked for "da je isto poimenovan", and making the name
do the work beats another dialog.

`resolve_source()` takes only a `basename()` inside those folders, so a
crafted `source` can't walk out of them. The server only listens on
127.0.0.1, but the page is HTML served to a browser and the cost of getting
this right is one function call.

### Refresh

Pulls the live Advanced Output into the current project. The dot on the
button lights when `AdvancedOutput.xml`'s mtime is newer than the project's
capture — polled via `/api/ping`, which returns only that mtime and
deliberately parses nothing.

Refresh **never edits hidden lists**, even for slices that just disappeared: a
slice that comes back keeps its hidden state, and the plugins ignore names they
can't find. It does ask for confirmation when the incoming slice names have
*zero* overlap with the project's, because that almost always means Arena has a
different project loaded and refreshing would silently swap the layout out from
under the sequences.

Sequences it *does* offer to recalculate — see below.

### Position anchors: a sequence is a movement, not a list of names

A hand-built sequence is authored by clicking shapes on a picture of the wall.
What the user is drawing is a **movement across that wall**; the slice names
are an implementation detail they never think about. So every step stores an
`anchors` array alongside `steps`: for each clicked slice, where on the wall it
was at the moment it was clicked.

Anchors are **normalised to the wall's bounding box**, not raw composition
pixels. Consequences, both wanted:

- Moving or rescaling the whole wall as a unit changes nothing at all.
- Nudging *one* slice remaps only around that slice.

`captureAnchors( seq )` re-derives them, and is called after **every** mutation
of `seq.steps` (canvas click, Fill, Fill Ping-Pong, Clear, add/remove step) —
if any mutation site is ever added without it, that sequence silently stops
following the layout. `remapSequencesToLayout()` rewrites the steps from the
anchors via `resolveStepFromAnchors()`: closest anchor→slice pairs first, and
unique *within a step*, so a 3-slice step can never collapse into a 1-slice one.

Refresh runs `layoutPositionsMoved()` (>0.005 normalised, on slices present in
both layouts) and offers the remap; *Remap to current positions…* in the
Sequences sidebar's `⋯` menu (`#remapBtn`, a `⟳` text button until Phase C/D)
runs it on demand. The same anchors also carry a sequence onto *another* wall
-- see "Import" under "Editor: Phases C and D". A sequence with no `anchors` (authored before this existed)
keeps its steps and simply adopts the current layout, so it follows from then
on — its original positions are genuinely unrecoverable.

**The remap is often a legitimate no-op.** If slices only nudged and nobody
swapped places, every step resolves back to the same name it already had. That
is the correct answer, and it means "the plugin still looks wrong" after a
remap is *not* a sequence problem — go look at the geometry the plugin actually
loaded (`Chaser:   slice[i] ... quad(...)` in Resolume's log, one line per slice
on every reparse) and compare it against Arena.

### Generated patterns are not listed in the editor

`L-R, R-L, T-B, B-T, PINGPONG, ODD-EVEN, CENTER OUT, RND` are recomputed from
the visible slices on every save and written into `ChaserSequences.json`, but
never shown in the editor's list — the user's explicit instruction: "Te naj
bodo vedno narejeni [...] Prikazi tukaj samo tiste ki jih sam delam." They're
picked in Resolume's own Sequence dropdown, not here.

Two constraints fall out of that:

- **The generated block is written first and always has the same length**, so
  its indices never move. A Chaser instance pointing at `PINGPONG` keeps
  pointing at it however many sequences you add or delete.
- **RND is seeded from the slice names, not `Math.random()`.** It's
  regenerated on every save, so a real RNG would reshuffle it under your feet
  mid-show every time you touched anything. Same wall → same shuffle; it only
  changes when the slice set does.

`uniqueSequenceName()` also refuses the generated names, so Resolume's
dropdown can never show two entries with the same label.

## Two dropdowns: `Pattern` vs `Sequence`

The plugin panel splits the one flat sequence list in `ChaserSequences.json`
into two `FF_TYPE_OPTION` controls, on request ("Zelim lociti sekvence od
defolt ze vgrajenih sekvenc ... da je gumb kot scaling"):

- **`Pattern`** — the editor's generated patterns (L-R, PINGPONG, ODD-EVEN,
  …), with **`Off` always first**.
- **`Sequence`** — only the sequences the user authored; `(none)` when there
  are none.

`Pattern != Off` wins over `Sequence`. That is the *only* interaction between
them, deliberately: it keeps "why isn't the sequence I picked playing?"
answerable by looking at one control.

Details that matter:

- **The split is by the `generated` flag, never by name.** `SequenceFileParser`
  now parses it (`ParseBool`); renaming a pattern in the editor can't break
  the grouping. Both dropdowns are still populated at *runtime* from the
  file — a hard-coded pattern list in C++ would silently stop matching the
  day the editor's `PRESETS` change.
- `userSequenceIndices` / `patternSequenceIndices` map a dropdown position
  back to a slot in `cachedSequences`, so neither dropdown cares where its
  entries sit in the file.
- Both keep their selection pinned **by name** across a rebuild, the same as
  the single dropdown did.
- **Parameter indices shifted.** `Pattern` is index 1 (panel order *is*
  parameter order in FFGL, and it had to sit next to Scaling), so everything
  after it moved up one. A Chaser or Bumper saved in an older composition
  comes back with its values one slot out of place. Accepted deliberately;
  the alternative was appending `Pattern` after `Release`, which is not
  where it belongs.
- Applied to **Chaser and Bumper**. `Random` has no sequence concept — it
  only reads `hiddenSlices` — but its verbatim copy of
  `SequenceFileParser.{h,cpp}` was synced anyway to keep the three identical.

## Envelope and View (Phase B, plugin side)

The derived plugin file (`ChaserSequences.json` and every
`ChaserSequences - <name>.json`) gained two optional top-level keys, written by
the editor and absent in older files:

```
"views":     [ { "name": "Krila",  "slices":  ["Slice 1", ...] }, ... ]  // slices VISIBLE in that view
"envelopes": [ { "name": "Udarec", "samples": [256 floats, 0..1] }, ... ] // opacity at k/255 through the step
```

All three copies of `SequenceFileParser` (Chaser/Bumper/Random) parse both,
into `ChaserView` / `ChaserEnvelope`, through two optional out-pointers on
`ParseSequenceFile` (the old 3-argument call still compiles). Rules, all
covered by the scratch test (`scratchpad/phaseB_plugin/run_tests.sh`):

- **A malformed ENTRY is skipped, not fatal** — no/empty/non-string name, a
  view without a `slices` array, an envelope with < 2 samples or any
  non-numeric sample, or a repeated name (the dropdowns pin by name, so a
  duplicate could never be selected). Non-string slice names inside a view are
  dropped one by one. Only broken JSON *syntax* still fails the whole file,
  because that is what a half-written file looks like. Views/envelopes are
  handed over only on success.
- Samples are clamped to 0..1 and **any count ≥ 2** is accepted:
  `SampleEnvelope()` interpolates linearly between whatever is there, so the
  plugins never depend on the editor's 256.
- Numbers are parsed by a hand-written, **locale-independent** reader, not
  `strtod`: a host that called `setlocale()` with a comma locale would read
  `0.5` as `0`.

### Envelope (Chaser, Bumper, Random)

`FF_TYPE_OPTION`, **right after Release** — Release was the last parameter in
all three, so no index moved (Chaser 8, Bumper 14, Random 8 after View).
Entry 0 is **`Linear`** = the Sustain/Release fade exactly as before, so every
saved composition plays unchanged. Entries 1..N are the file's curves in file
order, rebuilt with `SetParamElements(raiseEvent=true)` and pinned by **name**,
with the same placeholder rule as Sequence/Pattern (a list holding only
`Linear` never overwrites the remembered curve; the setter only records a name
from a real list).

- **Only the final step's fade is replaced.** Echoes still holds the hit at 1
  for its `hold`; then `gate = SampleEnvelope( t )`, `t` 0..1 through the one
  final step (Chaser: steps; Bumper: Fade Speed duration; Random: reshuffle
  interval). Past that step the gate is **0** even if the curve doesn't end at
  0 — the same place Linear always reached 0.
- That logic is one free function, **`HitGate()`**, identical in all three
  `.cpp` files (Chaser's in steps, the others in seconds); Chaser's look-back
  loop is `SliceGateAtStep()`. Both were lifted out of `ProcessOpenGL`
  unchanged so they can be tested without GL; the test proves Linear output is
  **bit-identical** to the old inline code over a large grid. Keep them in
  step with each other and with the editor's `previewGate()`.
- **Sustain and Release are hidden while a curve is selected**
  (`SetParamVisibility(…, raiseEvent=true)`), shown again on Linear. Keyed on
  what actually plays (`SelectedEnvelope()`), so a selection that doesn't
  resolve (missing file, deleted curve) shows the controls really in effect.
  Safe from inside a setter, including the default push `instantiateGL` makes
  before `InitGL`: `SetParamVisibility` only sets a pending-event flag
  (`FFGLPluginManager.cpp`), no GL and no host call, and raises nothing when
  the state didn't change. *Not yet confirmed in Resolume* that the panel
  hides them live — if it doesn't, the values still do nothing under an
  envelope, so the fallback is simply to leave them visible.

### View (Random; Sampler has the same one)

`FF_TYPE_OPTION` at **index 1, right after Project** (it narrows the wall you
just picked), which shifted every later Random index by one — the user's call,
same trade as Project and Pattern. Entry 0 **`All`** = every slice minus
`hiddenSlices`, the old behaviour. A custom view **replaces** the hidden
filter rather than adding to it: its `slices` list is already the set the
editor shows in that view, and `hiddenSlices` belongs to the implicit All.
Slices outside the view are dropped exactly like hidden ones — never picked
by the shuffle, and out of the hit test, so a slice underneath one the view
leaves out becomes reachable. `Max Slices`' `totalSlots/2` cap follows the
view's size.

A view that matches **none** of the loaded slices (empty, renamed, authored
for another wall) **draws black** since Phase C. It used to leave zero slices,
and the shader's deliberate "nothing loaded" fallback then passed the clip
through unmasked — i.e. picking an empty view mid-show flashed the whole clip
onto the wall. That was originally kept on the reasoning that blacking out
"would need a new shader uniform"; it doesn't: the plugin uploads one
never-hit column (opacity 0) and sets `SliceCount 1`, so every pixel takes the
ordinary "outside every slice" path. No shader change, so nothing to
remove/re-add. Outliner/Tiler/Sampler do the same with an inside-out bounding
box. `All` with zero slices loaded still passes through. Logged once per view
(`Random: view '…' matches none of the loaded slices; nothing is drawn`).

Random's **Project setter now reloads the file inside the setter**, like
Chaser's always has: Resolume restores setters in index order, and View (1)
and Envelope must resolve against the restored project's lists, not the
editor-active one's.

## 1024 slices (Phase C)

`kMaxSlices` is **1024** in every slice plugin (Chaser, Bumper, Random, Outliner, Tiler, Sampler, Wiper, Delayer and the blends);
it was 256. It is the width of the `SliceData` texture, one column per slice:
1024 × 3 RGBA32F = 48 KB, and GL 4.1 core guarantees `GL_MAX_TEXTURE_SIZE` ≥
16384 (the M3 Pro reports 16384), so there is headroom both ways. Slices past
the cap are dropped in file order — as before — but **now logged once per
distinct count** (`Chaser: N visible slices, only the first 1024 (file order)
are drawn`). The old silent cut looked exactly like a parser bug.

### The per-frame CPU path had to change with it

Measured on the real `ProcessOpenGL` at 1024 slices, Echoes 8, a 16-step
sequence lighting the same half of the wall on every step (the worst case for
a scan: the other half searches every step in the window and never matches):

| | before | after |
|---|---|---|
| Chaser | 4.1 ms/frame | 0.2–0.3 ms |
| Bumper (40 history entries live) | 20.3 ms/frame | 0.3 ms |
| Random (360 Manual selections live) | 2.6 ms/frame | 0.3 ms |

The cause was `IsSliceActiveInStep`'s linear string scan of each step, asked
slices × window times a frame. Fix: **`cachedStepSets`** — every sequence's
steps as `unordered_set<string>`, rebuilt by `RebuildStepSets()` on every
reparse and on the clear when the file goes away, so it can never index a
list it wasn't built from. `IsSliceActiveInStep` / `SliceGateAtStep` are
templated over the step type, so the parsed lists (what the test harness
feeds) and the sets (what the plugin plays) answer through **one** membership
rule; the scratch test proves sets == lists bit for bit. The hidden filter
became a per-frame `unordered_set<string_view>` and each quad's area is
computed once for the smallest-first sort instead of twice per comparison.
Random's equivalent is `SelectionGates()` (see `../Random/CLAUDE.md`).

### The GPU hit test is the real limit at 1024 — not fixed

`chaser.frag` (and the verbatim copies) test every slice per pixel until the
first hit. That is linear in the slice count, and at 1024 slices tiling a
1920×1080 composition it costs **~19 ms of GPU per frame** on the M3 Pro
(80 slices: 1.8 ms, 256: 5.0 ms) — on its own enough to drop below 60 fps.
Sampler's loop, which rejects on a bounding box first, is ~12.7 ms at 1024.
A real fix is a coarse spatial grid (cells → candidate slices, built once per
reparse, uploaded as a second texture) so each pixel tests a handful of
slices instead of all of them. That is a shader + texture-layout change in
every copy of the hit test (and Outliner/Tiler carry their own), so it was
left as a decision rather than done in passing. Numbers:
`scratchpad/phaseC1/bench/frame_bench*.txt`.

## Scaling: Mask / Fill / Stretch (Phase D)

Same three modes as the reference product, same meaning (its docs, §4.1 of
the research notes): **Mask** "cuts holes" — the clip stays where it is on the
canvas and the slices only gate it, which is all the plugin did before.
**Fill** "shrinks your content to fill the whole slice, while maintaining the
aspect ratio. It crops off any parts that fall outside the slice." **Stretch**
is Fill without the aspect ratio: the whole frame squeezed into each slice.
Identical in Chaser, Bumper and Random (`ScaledSample()` in each
`shaders/*.frag`, verbatim copies; the C++ only uploads `uniform int Scaling`
clamped to 0..2).

### How it works

- **The hit loop is unchanged.** It still finds the first containing slice
  (smallest-first upload) and its gate; it now also remembers *which* slice.
  Only after the loop, and only when `Scaling != 0`, is the colour replaced by
  `ScaledSample( hit, pixelPos )`. So the gate, Echoes, envelopes and views
  behave exactly as before — Fill/Stretch change *what* a lit slice shows,
  never *whether* or *how brightly* it is lit — and one slice costs one solve
  per pixel, not one per slice tested.
- **Mask never enters the new code** and is verified byte-identical to the
  pre-Phase-D build (Chaser, Bumper, every Random view, a half-faded gate).
  Keep it that way; anything that shifts Mask by one LSB changes every show
  the user has saved.
- **Slice-local (u,v) by inverse bilinear**, copied from
  `../Tiler/shaders/tiler.frag` (`InvBilinear`, including both of its traps —
  the larger-component `den` divisor, which is a real division by zero for a
  90° slice, and the `k2 ≈ 0` parallelogram branch, which is the *common*
  path because a rotated `InputRect` is a parallelogram).
- **u runs along the slice's own top edge, v down its own left edge.**
  Resolume writes `InputRect` as the slice's own top-left, top-right,
  bottom-right, bottom-left — checked in the user's real XML, where the
  `orientation="1.5707…"` slices in `HalaTivoli.xml` start at the top-*right*
  on screen. So a rotated slice gets the picture along its own axes, which is
  exactly what lands upright on the panel it feeds. The winding is normalised
  first (swap v1/v3 when the signed area is negative, `v0` kept) — without
  it a quad written the other way round would silently transpose the picture.
- **Fill = cover.** `visible = frameAspect > sliceAspect ? (sliceAspect /
  frameAspect, 1) : (1, frameAspect / sliceAspect)`, then `local = 0.5 +
  (local − 0.5) · visible`: the frame is scaled until it covers the slice in
  both directions, centred, and the overflow cropped. `sliceAspect` comes from
  the **mean lengths of opposite edges**, never the bounding box (a 30° slice's
  bbox has a completely different aspect). `frameAspect` is `CanvasSizePx`'s:
  Mask shows the input 1:1 on the canvas, so that is the shape the picture
  really has.
- **One Y flip, in exactly one place.** `local` is top-left based like
  `InputRect`; the texture's `t` runs up, so the lookup is
  `vec2( local.x, 1 − local.y ) · MaxUV`. This is the same top-left vs
  bottom-left trap as `pixelPos` (root `CLAUDE.md`); dropping it shows every
  slice's picture upside down, adding a second one undoes the first.
- **`textureLod( …, 0 )`, not `texture()`.** The lookup runs in non-uniform
  control flow (only where a slice was hit), where implicit derivatives are
  undefined.
- **Edge cases, all deliberate:** outside every slice stays black (the gate
  there is 0 whatever the mode); `SliceCount 0` (no screen setup) still
  passes the clip through untouched, *unscaled*; Random's never-hit column for
  an empty view is never "hit", so it stays black too. A slice nested in
  another gets its own whole frame; in Random, a view that leaves the nested
  one out drops it from the hit test, so the outer slice owns that area and
  shows its own picture there.

### Default is Mask, not Fill — don't "fix" it to match the reference

The reference product defaults to Fill, and so did this param while it was
hidden (default `1`, harmless because Fill rendered as Mask). It now defaults
to **Mask (0)**. The reason is in the user's own compositions: Resolume writes
a parameter into the `.avc` **only when it differs from the declared
default**. Of the sibling instances in his saved shows, eight store
`<ParamChoice name="Scaling" … default="1" value="0"/>` (Mask) and several
Chaser instances carry **no Scaling entry at all** — those take whatever the
plugin's default is at load time. Leaving the default at Fill would have
re-projected the whole clip into every slice of those shows the first time
they were opened. With Mask as the default every saved instance, and every
newly added one, looks exactly as before; Fill/Stretch are one click away.
The stored meaning of the values (0/1/2) is unchanged.

### Known limitation: minification aliasing

Fill/Stretch squeeze a whole 1920-wide frame into what may be a 150 px slice
— 10×+ minification — with a single bilinear tap per pixel. The input has no
mip chain, so fine detail (thin lines, text) shimmers on moving content; the
nested slice in the test render shows it as moiré on the test card's grid.
Not fixed: a proper cure is a mip chain on a copy of the input, or a few taps
scaled by the slice's minification. Raise it with the user if it shows on the
wall rather than doing it in passing.

### Verified without Resolume

Offscreen renders of the real plugin classes (`scratchpad/phaseD1/`,
`tools/render.cpp` with an `INPUT=card` test card: position gradient, grid,
coloured corners and a chiral white "F") on an asymmetric wall — an
axis-aligned 600×300 slice with a small slice nested in it, a 30° slice, a
1500×40 strip, a 200×500 tall slice, and a 90° slice written the way Resolume
writes one. `tools/analyse.py`, 105 checks, all pass:

| check | result |
|---|---|
| Mask, default, gated Mask, Random per-view Mask vs pre-change build | byte-identical |
| every slice, Fill and Stretch, vs an independent Python model | 0 px off by >3/255 (max 1.0) |
| same, vs a Y-*mirrored* model | 49–95% off — the test can see a mirror |
| Stretch: slice-local corners | red/green/blue/yellow on every slice's own TL/TR/BL/BR |
| Fill: the F's aspect (coverage-weighted x/y spread on slice axes) | within 0.01–1.8% of the source's |
| Stretch: the same ratio | matches `(w/1920)/(h/1080)` within 1.5% |
| Fill on the 1500×40 strip | shows exactly the frame's middle 4.7% of height (the F's middle bar at u 0.4377..0.5317, model 0.4375..0.5312), full width |
| A and B written with reversed winding | byte-identical |
| gate under Fill/Stretch (Step 0.75 → 0.5) | lit = picture × 0.5 (±0.5), unlit black |
| Bumper Fill/Stretch, Random per-view | byte-identical to Chaser's pixels |

**Shader change:** the effect has to be removed and re-added in Resolume (or
Resolume restarted) to pick it up.

## Pixelmap mode (LED test cards + PNG export)

A second mode of the same window, reached with the `Sequences | Pixelmap`
switch: every slice is drawn as an LED test card (checkerboard, panel
coordinates, logo, metadata, deco) and exported as a PNG. Built to the Hybrid
Constructs "Creating Pixelmaps" description the user supplied.

**No FFGL code is involved and none should be.** A pixelmap is a picture made
in the browser and written to disk; `ChaserSequences.json` never sees it.
Settings live inside the project in `ChaserProjects.json`, which the plugins
don't read. `pluginPayload()` must stay untouched by this feature.

`server.py` needed nothing but two `STATIC_FILES` entries — `/api/asset` and
`/api/pixelmap`, and `outputVertices` / `screenWidth` / `compWidth` out of
`parse_screensetup()`, were all already there.

### Panel Size X/Y is pixels per panel, not a panel count

**The reference documentation is wrong here and its own screenshot proves
it.** The prose says *"Size X and Y are for the amount of LED panels in a row
and column"*, and that the physical size is the slice *"divided by the pixel
pitch"*. The numbers say the opposite, unambiguously:

- Size 200, pitch 5.00, slice 1008×1512 px
- shown physical size **5.0m × 7.6m** → `1008 × 5mm = 5040mm`, `1512 × 5mm =
  7560mm` ✓ (multiplied, not divided)
- shown grid 5 columns × 8 rows → `ceil(1008/200)`, `ceil(1512/200)` ✓

A panel *count* of 200 is also physically absurd. So Size X/Y is one panel in
pixels and physical size is `pixels × pitch`. Confirmed with the user before
building. Don't "fix" this back to the prose.

### `SLICE_DEFAULTS` is the user's own working setup, on purpose

The shipped defaults are not neutral house style — they are the settings the
user arrived at in his `HalaTivoli` project, folded in at his request so every
*other* project starts out the same. They came out of
`Preferences/ChaserProjects.json` → the project named by `activeProject`:

```
sizeX 200  sizeY 300      logo PixleMapLogo.png  logoSizePct 70
namePos Top Left          nameFontPct 5
powerPos/weightPos Don't Show
cross on  corners on      circle off  innerCircle off
```

Two consequences worth knowing:

- **`logo` is a filename, not blank.** `ChaserAssets/` is one folder shared by
  every project, so naming the file in `SLICE_DEFAULTS` is all it takes to make
  the same logo appear everywhere with nothing configured. A project overrides
  `logo` to use a different one, or sets it to `''` for none. A deleted file is
  safe: the load fails, `entry.failed` is set, nothing is drawn, and the export
  still completes because `awaitLogo()` resolves on `error` too.
- **Both circles ship off**, one turn after the inner circle was added. At a
  70% logo they run underneath it. They are not dead code — see the note below
  on why only one of the two can reveal a stretched output.

Because these defaults track a person rather than a principle, **`layout.js`
must not assert them**. It pins its own `BASELINE` into `pm.defaults` at the
top of each section and tests behaviour against that; §8 is the only section
that asserts what actually ships, and it exists so a later edit can't quietly
undo his setup.

### Logo and info font sizes are percentages of the slice's shorter side

`logoSizePct` 22, `nameFontPct` 2.2, `dataFontPct` 3.5 — all read as a percent
of `min(|ex|, |ey|)`, not as pixels.

Absolute pixels only look right at one slice size, and a real wall has none.
The reference card is a 1008×1512 slice where a 200 px logo and a 42 px name
read perfectly; the same numbers on the user's 426×347 slice made the logo
**58%** of the short side and stacked every label on top of it. That was the
reported bug, and no amount of tuning the numbers fixes it — a single number
cannot be right for two slice sizes at once.

The **shorter** side, not the area or the diagonal: it is what stops a long
thin slice (1655×168 is ordinary) from getting a logo taller than itself.

The keys were **renamed** rather than reinterpreted — `logoSize` →
`logoSizePct` and so on — because the unit changed. A stored `200` meant
200 px and would now mean 200% of the short side, i.e. a logo twice the
slice. `dropLegacySizes()` strips the old keys on load instead; the number in
them is a pixel count that no longer means anything.

Project-block font size stays absolute: it belongs to the whole map, so there
is no slice to be a percent of.

### Everything sharing an anchor stacks; nothing overlaps

The logo, the name and the data lines all default to `Center`. Drawn
independently they land exactly on top of each other, which is what a fresh
pixelmap looked like. `drawStack()` takes the items at one anchor, measures
them all, then lays them out as one column. `TopLeft` and `Resolution`
additionally **join into one line**
(`X 0,Y 0 // W 768 X H 1024`) when they share an anchor; move either to a
different position and they go back to being two labels. They no longer share
one by default — `topLeftPos` is `Top Left`, because it names the slice's
origin and printing it anywhere else makes you work out which corner it means.

### `Fit to Slice` is the default panel grid, and Size X/Y is a target

`panelMode` has two values. `Exact Pixels` is the original behaviour: Size X/Y
is a hard pixel size and the last row/column is whatever is left over.
`Fit to Slice` (default) treats Size X/Y as a *target*, takes the nearest whole
number of panels, and divides the slice by it, so every cell is identical and
none is clipped.

The user's real case: a 768×1024 slice at 200 px is 3.84 × 5.12 panels. Exact
draws 4 × 6 with a **24 px offcut** along the bottom — arithmetically honest
and useless as a test card, because the offcut reads as a mapping error at a
glance and its coordinate label claims an `F` row that isn't a row. Fit gives
4 × 5 cells of 192 × 204.8.

Rounding rather than flooring or ceiling: it stays closest to the size actually
asked for (5.12 → 5, 5.6 → 6).

**Anything sized off a cell must use the drawn cell**, `lenX * stepU`, not
`sizeX` — in Fit mode they differ. The coordinate font does; using `sizeX` gave
34 px where the cell wanted 32.64.

### At a middle anchor the logo owns the anchor, not the block

The logo is *not* just another item in the column. At a `... Center` anchor
`drawStack()` pins the **logo's own centre** to the anchor point and lets the
labels hang below it, instead of centring the whole column.

Centring the column looks equivalent and isn't. It puts the logo above the
slice's centre by half the height of everything under it — 65.6 px on a
639×516 slice at the defaults — and, worse, **moves the logo every time a
label is switched on or off**. Toggling Power alone shifted it 14 px; turning
all the labels off shifted it 65.6. So the logo drifts around while you
configure the card, which is exactly what "anchored" has to rule out. Pinned,
its position depends only on the anchor and its own size. `layout.js` §6 walks
every label combination and requires zero drift.

Only the middle row. `Top ...` and `Bottom ...` mean "pack against this edge",
where a block growing from the edge is right — and note `anchorUV()` insets
edge anchors by **2% of the slice** so labels don't touch the border, which is
easy to forget when writing an expected coordinate.

### Every label is prefixed, and the data lines are the dark ones

The wording is the reference card's, spelled out rather than terse:

| | |
|---|---|
| position | `X 0,Y 0` |
| resolution | `W 768 X H 1024` |
| physical size | `W 3.00(m) X H 4.00(m)` |
| power | `10.84A \| 230V \| 3 Phases` |
| weight | `Weight: 360.0kg` |

A card carries five numeric facts at once, so the prefix is what tells you
*which* one you're looking at from across a room — two unlabelled numbers
separated by a comma could be a position, a resolution or a size in metres.
Physical size is always metres to two decimals, never switching to mm below
1 m: a column whose unit changes with the slice can't be compared at a glance.

**Polarity:** data lines are dark badges with light text; the **name** is the
one that flips to a light badge, so it reads as the odd one in the column. This
is the way round the reference has it, and it is the right way round on a lit
wall — the data lines sit over a bright checkerboard, where a dark badge holds
up and a white one washes out. The name is also *smaller* than the data
(`nameFontPct` 2.2 vs `dataFontPct` 3.5), which looks backwards written down
but isn't: the name is one or two glyphs on an inverted badge and is already
the most findable thing on the slice, while the data is what somebody walks up
close to read.

Order within a shared anchor is logo, power, name, then the measurements. Power
sits *above* the name because that is the figure an electrician wants before
knowing or caring which slice this is.

### Power and weight are per square metre, and the reference card proves it

`powerPerSqm` 360 W/m², `weightPerSqm` 30 kg/m², `voltage` 230, `phases` 3 —
per m² of LED, the way panel datasheets and rental stock lists quote them, and
the only form that survives being applied to slices of different sizes.

These are not guesses. The reference card is 768×1024 px shown as 3.00 m ×
4.00 m, i.e. a 3.90625 mm pitch and exactly 12.00 m². At the numbers above:

```
weight  30 kg/m2 * 12.00            = 360.0 kg      -> "Weight: 360.0kg"
power   360 W/m2 * 12.00            = 4320 W
current 4320 / ( sqrt(3) * 230 )    = 10.844 A      -> "10.84A"
```

Both printed values fall out to the last digit, so the model is right rather
than merely close — including the three-phase divisor, which is the standard
`P / (√3 · V)` and not `P / (3 · V)`. Single phase is `P / V`.

`scratchpad/pmtest/refcard.js` re-derives every string on that card from the
real functions; it is the cheapest possible check that a change to the
formatting or the electrical maths still reproduces the thing it was copied
from.

### Two circles, and only one of them is a circle

`circle` is inscribed in the slice: built as a polygon in the slice's own unit
space, so on a non-square or rotated quad it comes out as the correctly fitted
ellipse. `innerCircle` (default on, `innerCirclePct` 80 = diameter as a percent
of the shorter side) is drawn with `arc()` straight in map space, so it stays
round at any slice aspect ratio and any rotation.

Having both is the point. The inscribed ellipse is stretched to the slice **by
construction**, so it looks correct no matter what the output does — it can
never reveal a stretch. A shape that is round in the pixelmap and arrives on
the wall as an oval says the output is being stretched, from across the room,
without measuring anything. That is what circles are on test cards for.

It works on a rotated slice because rotation preserves lengths and the
map→pixel transform is a uniform scale, so `min(|ex|, |ey|)` is the real
shorter side in pixels. Using the axis-aligned bounding box instead would
silently inflate the radius on every rotated slice; `scratchpad/pmtest/layout.js`
§5 pins that with a 31° slice.

**Trap when verifying it:** both SVG dumpers and `layout.js` originally threw
stroked arcs away (`arc() {}`, and a `stroke()` that only emitted M/L/Z), so a
check on the inner circle passed by drawing nothing at all. `layout.js` also
called `process.exit()` before the end of the file, so a section appended after
it never ran and still reported "all checks passed". Both were fixed; if a new
deco check looks suspiciously green, confirm the recorder actually records the
primitive and that the check runs before the exit.

### Auto Color gives every slice its own hue

`autoColor` (default on) spreads the hue of Color A evenly around the wheel in
slice order, descending, keeping Color A's and Color B's saturation and
lightness. So both colour controls stay live — they set the starting hue and
the two shades — instead of being dead while Auto Color is on. Slice 0 keeps
Color A exactly, so unticking the box is visibly a no-op for the first slice.

Hidden slices stay in the count: showing or hiding one must not recolour the
whole wall.

A wall of identically coloured test cards tells you nothing about *which* card
you're looking at from thirty metres up a truss. A hue does, without reading
anything.

Colours round-trip through 8-bit hex, so a hue read back out of one is
quantised by up to ~0.5°. Any test comparing hues needs a tolerance of about
1° — tighter than that measures the hex format, not the code.

### One renderer, two transforms

`drawPixelmap( ctx, tf, opts )` draws in **map space** — composition pixels
for the Input map, screen pixels for the Output map — and puts every point
through `tf`. The preview passes the fit-to-canvas transform; the export
passes identity onto an offscreen canvas the size of the composition (or the
screen). **The exported PNG is therefore the preview by construction.** Two
drawing routines would drift apart on the first fix; if a change ever needs
"just a small special case for export", it is the wrong change.

### The checkerboard is built in the slice's own unit space

`ex = v1-v0`, `ey = v3-v0`, `uv(u,v) = v0 + u*ex + v*ey`, `cellsU =
ceil(|ex|/sizeX)`. So a rotated slice gets a rotated grid, and the last cell
in each direction is clipped at `u/v = 1` rather than overflowing — which is
what keeps a test card off its neighbours.

**Deliberately no `ctx.transform()`**, even though it maps the unit square
onto the quad in one line: it would scale `gridWidth` out of its stated pixel
units and shear the coordinate text. Points are mapped by hand instead; there
are only tens of cells, so the cost is nil. Text is drawn upright at a mapped
anchor, and only `Info → Orientation: Rotated` turns it with the slice.

### Verified without a browser

The extension wasn't connected, so the renderer was checked the same way the
shaders are: `scratchpad/pmtest/harness.js` runs the **real** `pixelmap.js` in
a Node `vm` with a 2D context that records draw calls instead of painting,
against the **real** screen setups. It asserts cell counts equal
`ceil(w/200)*ceil(h/200)`, that no cell centre escapes its slice, that the
slice named `Slice` spans y 0..516 (no Y mirror), that the Output view really
draws `OutputRect` and not `InputRect`, and that on the rotated Odiseja wall
every cell edge is parallel to a slice edge (worst deviation: exactly 0°).
`svgdump.js` replays the same calls into an SVG so the result can be looked
at. Rebuild both rather than guessing if the pixelmap ever looks wrong.

**One false negative worth knowing:** Odiseja mixes rotated and axis-aligned
slices that overlap, so "collect the cells whose centre is inside the rotated
quad" also collects a neighbour's square cells and fails a correct renderer.
Render a one-slice fixture for that kind of check.

### Smaller decisions

- **Sparse overrides**, not a full settings copy per slice: `pixelmap.slices[
  name ]` holds only the keys that differ, over `pixelmap.defaults`, over
  `SLICE_DEFAULTS`. The reset arrow falls out of that for free — a row shows
  it exactly when the key is present.
- **Nothing selected = editing the defaults**, so "set the whole wall to
  128px panels" is deselect-and-type rather than select-all-and-type.
- **Overrides for slices that vanish are kept**, the same rule Refresh
  already follows for hidden names: a slice that comes back keeps its
  settings, and a stale entry is simply never looked up.
- **The Output view can be missing entirely.** Snapshots captured before the
  parser reported `outputVertices` have none, and the view says so instead of
  drawing an empty canvas. Real case: two of the user's three projects.
- **Logos wait before export, never before preview.** `awaitLogo` is awaited
  across every logo in use before the export canvas is drawn; the preview
  just redraws on `onload`. Without the await the PNG comes out logo-less
  whenever the image wasn't already cached — a bug that only shows on a fresh
  page load.
- **Set Folder is a `prompt()`**: WKWebView has no directory chooser, and
  `prompt` is already implemented in `ChaserEditorApp.m` (see the warning
  about the `WKUIDelegate` methods below — an unimplemented one makes a
  button like this silently do nothing).
- **Mode switching is one CSS class** (`body.pixelmap-mode`), not a DOM
  rebuild, so both modes keep their scroll positions and selections.

## Launching the editor (`chaser` command + the app)

`SequenceEditor/install.sh` installs two entry points:

- `chaser` — symlinked into the first writable directory on `PATH`
  (`/usr/local/bin` here). Opens the app; also `stop` / `restart` / `status`
  / `open` / `serve` / `autostart on|off`.
- `~/Applications/Chaser Sequence Editor.app` — double-click / Spotlight /
  Dock. Built from `ChaserEditorApp.m` by `install.sh` with `clang`.

Both point at the repo rather than copying it: editing `chaser-editor`,
`server.py` or anything in `static/` takes effect immediately (the app just
needs a reload, ⌘R). Only *moving the repo* requires re-running `install.sh`.

### The app owns the server's lifetime

Opening the app starts the server; quitting the app (⌘Q) stops it. Asked for
explicitly, and it also closes a bug that cost a full round of work.

`applicationDidFinishLaunching` used to **adopt** a server that was already
responding and leave it alone — "not ours to kill". The consequence was a
server that outlived every launch: one started on a Monday was still serving
on the Wednesday, from the source as it stood at Monday's import. When
`pixelmap.js` and `inspector.js` were added, that stale process 404'd both and
the page came up empty (see `saveState()` above for how that then ate the
user's projects). It now **stops whatever it finds and starts its own**, every
launch. Restarting a healthy server costs about a second and makes "the app is
running the current code" true by construction.

`chaser restart` had the mirror-image bug: it did `stop_server; open -a`, and
`open -a` on an already-running app merely activates it —
`applicationDidFinishLaunching` never fires again, so nothing started the
server back up. "Restart" reliably ended with **nothing running**. It now
`pkill`s the app first and waits for it to go, so the relaunch is a cold one.
(This is the same trap the testing notes below warn about; `restart` itself
walked straight into it.)

Autostart still works but is now near-pointless with the app installed, and
`chaser autostart on` says so: quitting the app stops the server regardless of
who started it.

### Why the app is a compiled Cocoa app and not a script or a browser window

It was both of those first. Two independent things forced it, in this order:

1. **TCC.** Both the editor and Resolume's preferences live under
   `~/Documents`, which is protected. When an `.app`'s `CFBundleExecutable`
   is a shell script, the process doing the access is `/bin/bash` — a system
   interpreter with no app identity — and TCC denies it with `Operation not
   permitted` and **no prompt the user could ever approve**. It fails only
   from Finder and works from the terminal (which already holds that
   permission), which reads exactly like "the app just doesn't do anything".
   A Mach-O executable inside the bundle carries the bundle's identity, and
   everything it spawns (bash → python3 → the server) inherits it.
2. **The Dock.** A Chrome `--app` window belongs to *Chrome*: no Dock icon
   of its own, no Cmd-Tab entry, and minimising it buries it under Chrome's
   icon. The user hit this immediately — "hočem minimizirati oz. poslati
   program v ozadje vendar ga potem zgubim ker se ne pojavi spodaj". Only a
   real app bundle with a real window gets its own Dock icon.

So: `WKWebView` on `http://localhost:8765`, own icon, own window, working
minimise / Cmd-Tab / ⌘Q. The page is byte-for-byte the one a browser gets.

Consequences worth knowing before touching `ChaserEditorApp.m`:

- **`NSAllowsLocalNetworking` in Info.plist is required.** App Transport
  Security blocks plain HTTP; without it the window comes up blank with no
  error anywhere.
- **The `WKUIDelegate` alert/confirm/prompt methods are required.**
  WKWebView silently swallows all three otherwise, and the editor uses them
  for every naming and deleting action — "+ New" would just appear dead.
  `prompt` must hand back `nil` on Cancel, not `""`: the JS treats a falsy
  answer as "backed out", and `""` would create a nameless sequence.
- **`runOpenPanelWithParameters` is required too — same trap, fourth
  method.** `<input type="file">` and `.click()` on it are *no-ops* in
  WKWebView until it exists: no picker, no error, no console message. The
  pixelmap's Logo `…` button shipped dead for exactly this reason. It must
  hand back `nil` on Cancel rather than `@[]` — an empty array reads as
  "chose nothing successfully" and leaves the input in a state where picking
  the same file again fires no `change` event. `WKOpenPanelParameters` does
  **not** expose the input's `accept`, so the png/jpg filter is hardcoded in
  the delegate and `uploadLogoFile()` re-checks the extension.
- **File drops are swallowed on `window`, not on the canvas.** A file dropped
  anywhere the page doesn't handle makes WKWebView *navigate to it* — the
  editor is replaced by the bare image with no way back but relaunching. So
  the handler catches every drop, including ones aimed at the sidebar or made
  in Sequences mode, and explains itself instead of eating them silently. It
  gates on `dataTransfer.types` containing `Files`, which is the only thing
  readable mid-drag, so ordinary in-page drags still work.

  **Debugging rule:** when something in this window does nothing at all —
  no error, no console output — suspect a missing `WKUIDelegate` method
  before suspecting the JS. Both known instances presented as "the button is
  dead". Check the server first: `POST /api/asset` and `GET /api/asset` can
  be exercised with `curl`/`urllib` in one pass, and an empty `ChaserAssets`
  folder proves the request never left the window.
- **The Reload menu item targets the app delegate explicitly.** Left to the
  responder chain it silently did nothing whenever the window wasn't key —
  AppKit disables a menu item no responder implements, so the click
  registers and nothing happens.
- **The app only stops the server it started itself.** One left running by
  `chaser serve` or the login agent is not the app's to kill just because a
  window closed.
- `~/Library/Application Support/ChaserSequenceEditor/app.log` records every
  launch and every launcher call. A GUI app that fails to start its server
  has no console to complain to, and "it opens an empty window" is not a
  diagnosable report.

### The launcher script

- **Autostart goes through the app bundle too**, not straight to python: the
  LaunchAgent runs `open -a "…/Chaser Sequence Editor.app" --args serve`,
  and the app's `main()` handles `serve` by starting the server and exiting
  before any window exists. A LaunchAgent running `python3 server.py`
  directly would hit the same TCC wall. Autostart is **opt-in** —
  `install.sh` never enables it.
- **`chaser-editor` finds python itself** rather than baking a path in at
  install time. LaunchServices hands the app a different environment than an
  interactive shell, and a hard-coded `/opt/homebrew/bin/python3` breaks the
  day Homebrew bumps a version.
- **"Is it running" is answered by querying the server**, never by trusting
  the pidfile — a stale pidfile after a crash or reboot would otherwise
  block startup forever. The pidfile only says *what to kill*.
- `cmd_stop` ends with an explicit `return 0`; without it a missing
  LaunchAgent plist made a successful stop report failure, which the app
  reads when shutting its own server down.

`AppIcon.icns` is committed. `make_icon.py` regenerates it (stdlib only, no
design tool in the loop) and only needs running if the icon should change.

### Two testing traps hit while building this

Both produced convincing false negatives; don't repeat them.

- `osascript … to quit` does **not** reliably kill this app. A stale
  instance survives, `open -a` then just activates it,
  `applicationDidFinishLaunching` never runs again, and the change under
  test looks broken. Use `pkill -f "Chaser Sequence Editor.app/Contents/MacOS"`.
- Sampling `lsof -iTCP:8765` in a loop **cannot** catch loopback HTTP — the
  connections are sub-millisecond. It missed a `curl` polling every 200 ms
  too. To prove the page actually loaded, check the mtime of
  `ChaserSequences.json`: the page calls `saveState()` on load, so a write
  at launch time is the proof.

## Monitor status files (`ChaserStatus/`)

Every slice plugin (Chaser, Bumper, Random, Outliner, Tiler, Sampler, Wiper and
the three slice blends) writes one small JSON per instance for the Sequence
Editor's monitor:

```
~/Documents/Resolume Arena/Preferences/ChaserStatus/<plugin>-<pid>-<instance>.json
{"plugin":"Chaser","instance":3,"pid":1234,"project":"","sequence":"Sequence 1",
 "pattern":"Off","envelope":"Linear","step":0.42,"stepIndex":6,"stepCount":16,
 "slices":80,"geometryFile":"/…/HalaTivoli.xml","updatedAt":1796170000.0}
```

`src/StatusWriter.h` does it, **header-only and byte-identical in every folder
that has it** (same independence rule as the parsers). Header-only so no
harness or build script that lists a plugin's `.cpp` files by hand had to
change. What the fields mean:

- Dropdowns are reported as the **label Resolume shows** (`"All Slices"`,
  `"Off"`, `"Linear"`, `"All"`), straight from the plugin's own
  `last*DropdownNames[index]`. `project` is `selectedProjectName`, so `""` is
  `Active (editor)`.
- `stepIndex`/`stepCount` describe what is **playing** (the pattern when
  Pattern isn't Off); both are `0` when no sequence is chosen.
- Fields a plugin doesn't have are **omitted**, not sent empty: Bumper has no
  `step` (no Step param); Outliner/Tiler no `envelope`; Sampler only
  project/view/slices/geometryFile. Random's `stepIndex` is a running count of
  selections made, with `selected` = size of the newest selection still fading
  (0 = wall dark) and `mode`. Wiper adds `mode`; its Manual `stepIndex` is the
  last Next-fired step.
- `"allHidden":1` is added only while every loaded slice is hidden (see
  "Hidden slices"); the monitor shows a neutral `all slices hidden` instead
  of `0 slices`, which would otherwise read like "nothing loaded". Neutral
  because what the wall shows then depends on the plugin: Chaser draws black,
  Delayer with Show Original shows the clip, Outliner draws nothing.
- `instance` is the plugin's own `instanceId` where it has one (so it matches
  `created instance #N` in the log), else StatusWriter's own per-bundle counter.
- **MaskBlend writes nothing** — it has no slices, sequence or project, so a
  file would only say "an instance exists".

The rules, each of which is the reason for a line in the header:

- **Never in Preferences itself.** Every plugin re-lists its Project dropdown
  when the Preferences directory's mtime moves. A file written (or renamed)
  there once a second would re-list projects once a second in every instance.
  Inside `ChaserStatus/` only that folder's mtime moves; the one exception is
  the first `mkdir`, once per machine. `ListSequenceProjects()` and
  `server.py` both filter on the `ChaserSequences - *.json` name, so the
  subfolder itself is invisible to them (verified, not assumed).
- **At most once a second, by steady clock**, gated before anything is
  assembled; **atomic** (`.<name>.tmp` in the same folder, then `rename`).
- **Never throws, never fails the frame.** C stdio plus `error_code`; the
  first failure is logged once ("status file cannot create … monitor only"),
  then silence. If `Preferences` itself is missing it does **not** create it
  (`create_directory`, not `create_directories`).
- **Numbers are formatted without `%f`/`%g`.** Those follow the C locale, and a
  host that calls `setlocale()` with Slovene turns 0.42 into `0,42` — invalid
  JSON. Proven: the test harness runs under `sl_SI.UTF-8`, where `printf`
  really does print `0,50`. Non-finite numbers become `0`.
- **Strings are escaped properly**: quotes, backslash, control characters
  (`\u00XX`); valid UTF-8 passes through; an invalid byte becomes `�`, so
  one odd name can't make the whole file unparseable.
- **Written only from `ProcessOpenGL`**, which Resolume calls only while it
  renders the instance — so an `updatedAt` that stops advancing means "not
  rendering now", not "gone". The destructor deletes the file; a file left by
  a crashed Resolume is recognisable by its dead `pid`. Reaping those is the
  editor's job, not the plugin's.

Verified (`scratchpad/phaseD5/status/`): all eleven plugins that write one (Delayer included), fresh and
pre-existing `ChaserStatus/`, fake HOME — file appears, 4 writes in 3.5 s at
≥1 s spacing, valid JSON, Preferences mtime unchanged after the first write
(and never when the folder pre-existed), no `.tmp` left, file gone after
destruction; hostile sequence/view names round-trip exactly.

## Builds are Release by default

Until Phase D5 every plugin built at **-O0**: no `CMakeLists.txt` set
`CMAKE_BUILD_TYPE`, every `build/CMakeCache.txt` had it empty, and an empty
build type on a single-config generator means no `-O` flag at all. Each
`CMakeLists.txt` now defaults it to `Release` (`-O3 -DNDEBUG`, also for the
FFGL SDK it builds) when nothing else was asked for; `-DCMAKE_BUILD_TYPE=Debug`
still wins and Xcode-style multi-config generators are left alone. Because the
check is `NOT CMAKE_BUILD_TYPE`, an existing build dir with the empty cache
entry is upgraded on its next configure. CPU timings in older notes here were
measured on -O0 bundles (see `../Bumper/CLAUDE.md`, where `-O2` was ~20×
faster on the history walk).

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target Chaser
cmake --build build --target install_dev   # symlinks bundle into Extra Effects
```

**Shaders load from disk at `InitGL`** (`CHASER_SHADER_DIR`), same dev-loop
convention as SliceEdge: **every shader change requires remove/re-add of the
Chaser effect in Resolume** (or restart) — a rebuild alone isn't enough.

**Screensetup XML and Sequence File changes are different**: both are
re-read via an mtime check **once per `ProcessOpenGL` call**, so edits to
Advanced Output or to a sequence in the editor app show up live within
about a frame, with no remove/re-add needed — a real improvement over the
shader-reload limitation above, not subject to the same caveat.

I cannot drive the Resolume GUI or a browser myself. The user does all
in-app/in-browser testing (often with screenshots) and reports back — treat
their description of on-screen behavior as ground truth over my own
reasoning about the shader/parser.

## Excluded on purpose (don't re-propose)

- **No live Advanced Output Slice-geometry API** — still confirmed
  impossible; the fix was reading the saved XML file, not a new API.
- **No Blend Mode param** — rejected for SliceEdge for the same reason:
  the user uses Resolume's native per-layer Blend Mode.
- **No dedicated Strobe/Pulse mode** — `Sustain`/`Release` already give a
  hard on/off cut when set to extremes (e.g. `Sustain=1, Release=1`), same
  as SliceEdge's rejected-mode reasoning.
- **No internal clock / no cross-instance sync mechanism** — removed
  entirely in the v2→v3 rewrite (see "Architecture history" #3). `Step` is
  externally driven; with one Chaser instance per wall there's no
  cross-instance sync problem to begin with.
- ~~No Fill/Stretch~~ — **built in Phase D** and the `Scaling` param is
  visible again (same index; it was hidden, never removed, so nothing moved).
  See "Scaling: Mask / Fill / Stretch (Phase D)". Two things from that
  section that look like tidy-ups and are not: the default stays **Mask**,
  not the reference product's Fill, and Mask must stay byte-identical.
- **Native macOS app (Swift/SwiftUI) for the sequence editor** — a local
  Python + HTML/Canvas web tool was chosen instead: no Xcode/Swift toolchain
  alongside the C++/CMake plugin, faster to iterate.
- **General-purpose vendored JSON library** (e.g. nlohmann/json) — the
  sequence file's shape is narrow and fixed, so `SequenceFileParser.cpp` is a
  small hand-rolled recursive-descent parser instead, keeping the same
  minimal-dependency philosophy as choosing tinyxml2 (2 files) over a
  heavier XML library for `ScreenSetupParser.cpp`.

## Key implementation details

- **The shader flips Y before the point-in-quad test.** OpenGL's `uv` has
  its origin at the **bottom** left; Resolume's Advanced Output XML measures
  `InputRect` from the **top** left of the composition. So `pixelPos` is
  `vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx`, not `uv * CanvasSizePx`. Without
  the flip every slice is mirrored about the composition's horizontal centre
  line. This shipped broken for a long time because it is **invisible on a
  vertically symmetric test wall** — the mirrored slice lands exactly where
  another slice is, so the mask still lines up and only the *order* of the
  chase looks odd. It was finally caught from a screenshot of Resolume's
  output with slice outlines on: all four lit rectangles matched the four
  slices' `1080 - y` ranges to within a couple of pixels. The same line
  exists verbatim in `Bumper/shaders/bumper.frag` and
  `Random/shaders/random.frag` and was fixed in all three.
  Diagnostic trap this produced: "the plugin is playing the *old* slice
  positions" is what a Y mirror looks like from the user's chair, and it
  sent a whole round of work at the sequence data instead of the shader.
  When positions look wrong, compare the plugin's own per-slice log lines
  (`Chaser:   slice[i] ... quad(...)`, printed on every reparse) against
  Arena before touching sequences.
- **Slice data goes in a TEXTURE, never uniform arrays.** This was the
  single hardest bug in this plugin's history: `uniform vec2
  SliceVerts[1024]` + `uniform float SliceOpacity[256]` looked fine but the
  driver pads each default-block array element to a full `vec4`, giving
  5136 components against an Apple M3 Pro limit of **4096**. The program
  refused to link, `InitGL` returned `FF_FAIL`, and the SDK then silently
  deleted the instance — so the effect simply never rendered, with **no
  error anywhere in the Resolume log**. Slice geometry and opacity now
  travel in an `RGBA32F` texture (3 rows: v0/v1, v2/v3, opacity) read with
  `texelFetch`, which has no such limit. Don't reintroduce large uniform
  arrays.
- **Validate shader changes offline before shipping them.** A ~60-line
  host program creating a headless CGL 4.1 core context, compiling the real
  `.vert`/`.frag` from disk and printing `glGetProgramInfoLog` plus
  `GL_MAX_FRAGMENT_UNIFORM_COMPONENTS` is what finally produced the exact
  driver error above, after several blind round trips through the user.
  Rebuild that harness rather than guessing whenever a shader misbehaves.
- **A parameter setter must never return `FF_FAIL`.** The SDK's
  `instantiateGL` (`vendor/ffgl/source/lib/ffgl/FFGL.cpp:288-332`) pushes
  every parameter default into a fresh instance *before* calling `InitGL`
  and deletes the entire instance the moment any setter fails. An unknown
  index therefore has to be logged and ignored, never rejected.
- **`Echoes` HOLDS a hit visible for that many extra steps**, then plays
  the Sustain/Release fade over one final step — matching "each step will
  remain visible for 4 steps instead of 1, before it fades out". The first
  implementation instead stretched one envelope across a `(1+Echoes)`-step
  window, which merely made everything slower and dimmer; the user reported
  `Echoes = 1` as "like no echo at all". The look-back window is also
  capped at the sequence length so it can never wrap and re-match the same
  slice from the previous cycle.
- **`Echoes` is a `FF_TYPE_STANDARD` slider, not `FF_TYPE_INTEGER` — don't
  switch it back.** Resolume draws an integer param as a `-`/`+` stepper with
  no draggable slider, and the user could not set it that way ("echos ni na
  sliderju ... da ni samo tako 0 1"). Standard makes it a real slider like
  Sustain/Release, and `echoes` is kept a **float** (fractional hold, e.g. 2.5
  steps) so the whole travel is useful. The range is **0–8**, not 0–32: at 32
  one step was 3% of the slider and unhittable; 8 puts the useful values (0–4)
  across the first half. `windowLength` therefore rounds up: `ceil(holdSteps)+1`.
  Applied to **all five** plugins that carry Echoes (Chaser, Bumper, Random,
  Outliner, Tiler) — Bumper/Random hold in *seconds* (`duration * echoes`),
  which a fractional echoes suits even more naturally. Saved comps read Echoes
  back on the new 0–8 scale, so an older instance needs it set once.
- **`Echoes` is taken in real units — no `Denormalize`.** With
  `SetParamRange` the host sends the number on the slider, not 0–1 (root
  `CLAUDE.md` → "`SetParamRange` means the parameter speaks REAL units"). The
  old `Denormalize( value, 0, 8 )` made a slider reading "1" hold 8 steps;
  the user's saved compositions hold Echoes values above 1, which is what
  proved it. `AddRangedParam` registers it.
- **Project reloads the sequence file inside its setter.** Resolume restores a
  saved composition by calling the setters in index order, Project (0) before
  Pattern and Sequence. Loading the project's file only on the next frame meant
  Sequence's saved index was resolved against the *Active* project's list, the
  name then went missing in the real project's list, and every instance on a
  non-active project came back playing its first sequence. Gated on the name
  actually changing, which also stops `UpdateProjectDropdownIfChanged`'s call
  back into the setter from recursing.
- **A placeholder-only list never overwrites the remembered selection.** A
  missing, half-written or unparseable file rebuilds the dropdowns as just
  `All Slices` / `Off`; overwriting the remembered name then would reset the
  selection permanently, even after the file came back.

- **Both files must load in the CONSTRUCTOR, not only in
  `ProcessOpenGL`.** This is the single most important thing in this file;
  it cost three rounds of "the plugin does nothing" before the Resolume log
  (`~/Library/Logs/Resolume Arena/Resolume Arena log.txt`, where every
  `FFGLLog::LogToHost` call lands — always check it first when diagnosing)
  proved it: sequences logged fine at construction while **no slice message
  ever appeared**, because `ReloadScreensetupIfChanged()` only ran inside
  `ProcessOpenGL`, and Resolume only calls that while the effect is
  actually rendering a frame. Until something rendered, the plugin knew
  about zero slices — and with zero slices the shader passes everything
  through, which reads exactly like "the effect is broken." Both reloads now
  run at the end of the constructor *and* at the top of `ProcessOpenGL`.
- **Neither reload may fail silently.** The `else if` that logs an
  unreadable file originally required `lastXmlReadable` to be true, so a
  file that was *never* readable logged nothing at all — a bad path looked
  identical to "loaded fine, just empty." Both reloads now also log on the
  first check (`!xmlCheckedOnce` / `!sequenceCheckedOnce`).
- **File reloads must run before `ProcessOpenGL`'s input-texture early
  return, AND the sequence file must also load in the constructor.** This
  cost two rounds of user-reported "Sequence just says (none)" before the
  real cause was found; keep both properties.
  1. *First (partial) cause:* `ReloadSequenceFileIfChanged()` was gated
     inside `if (sequenceSource == kSourceSequenceFile)`, so the dropdown
     never repopulated while Sequence Source sat on its Pattern default.
     Hoisted out — Sequence is always live, matching the real product.
  2. *Actual root cause:* every file reload sat **below**
     `if (pGL->numInputTextures < 1 ...) return FF_FAIL;`. A clip with no
     content produces no input texture, so `ProcessOpenGL` bailed at that
     line and neither the screensetup XML nor the sequence JSON was ever
     read — the plugin did nothing at all and the dropdown kept the
     constructor's "(none)" placeholder. Both reloads now run at the very
     top of `ProcessOpenGL`, before that check.
  3. *Also:* even with (2) fixed, the dropdown would only fill in once the
     layer rendered its first frame. `ReloadSequenceFileIfChanged()` is
     therefore also called at the **end of the constructor** (after
     `PT_SEQUENCE`'s `SetParamInfo`/`SetParamElements`, which it depends
     on), so the dropdown is correct the instant the effect is added.
  Verified independently that `SequenceFileParser` parses the real
  `ChaserSequences.json` correctly and that `SetParamElements` is a
  genuine runtime-updatable call (`FFGLPluginManager.cpp:414-432`, raises
  `FF_EVENT_FLAG_ELEMENTS`) — neither of those was ever the problem.
- All sequencer logic (current step, fade blend, pattern/sequence
  membership) runs **once per frame in C++** in `ProcessOpenGL`, iterating
  over the parsed+filtered+sorted slice list, producing one
  `SliceVerts[]`/`SliceOpacity[]` uniform array pair for the shader — no
  per-pixel sequencing logic, unlike SliceEdge's edge ray-marching.
  `chaser.frag` just finds which slice's quad (if any) contains the current
  pixel and multiplies by its precomputed opacity.
- **`InputRect` can be genuinely rotated** — confirmed on a real rig (a live
  Advanced Output setup with `orientation="-0.72..."` radians and 4
  non-axis-aligned vertices), not just a theoretical edge case. The
  originally-planned axis-aligned bounding-box simplification (mirroring
  SliceEdge's precedent for *rotated slice edges*) turned out to be wrong
  here: it made neighboring rotated slices' boxes visibly overlap. Fixed by
  keeping the real 4-vertex quad end to end — `ScreenSetupParser`/
  `server.py` store `x0..x3,y0..y3` in original order, `chaser.frag` and
  `SequenceEditor/static/app.js` both do a proper point-in-convex-quad test
  (cross-product sign check across all 4 edges, works for either winding
  order) instead of a bounding-box test. `minX/minY/maxX/maxY` is kept only
  as a convenience bounding box (canvas fit, composition-size sanity check,
  and the Sort Direction centroid math uses the true 4-vertex average, not
  the bbox center) — **never** for point-in-slice testing.
- **`ScreenSetupParser.cpp`** (tinyxml2, vendored at `Chaser/vendor/tinyxml2/`
  — Chaser-only dependency, not shared with SliceEdge, see `../CLAUDE.md`'s
  sharing rule) walks `ScreenSetup > screens > Screen > layers > Slice >
  InputRect > v`, extracting each slice's name and its real quad from
  `InputRect` specifically — **never `OutputRect`**, since the user's stage
  can have an advanced setup (stacked/rotated physical screens) where the
  output-side transform diverges wildly from the input; `InputRect` is
  "which part of my Resolume composition feeds this slice," the only thing
  Chaser needs.
- **`SequenceFileParser.cpp`** (hand-rolled recursive-descent JSON parser)
  reads `ChaserSequences.json` into `vector<ChaserSequence>`. Both parsers
  are exception-free by construction and degrade every malformed-input case
  to "return false / skip this element," never a crash.
- **mtime-gated reload**, checked once per `ProcessOpenGL` call for both the
  XML and (when `Sequence Source = Sequence File`) the JSON file — cheap
  `stat()`, only re-parses on an actual change.
- Integer params (`Steps`, `Width`, `Random Seed`, and the `Sort
  Direction`/`Sequence Source`/`Pattern` option indices) round with
  `static_cast<int>(value + 0.5f)` on `SetFloatParameter` — these feed real
  C++ array-index/modulo logic where float round-trip noise would be a bug.
- **Bounce clamps its window** to `[0, totalSlots - width]` instead of
  wrapping — a wide comet compresses against the wall on reflection rather
  than teleporting part of itself to the opposite side. Forward/Backward/
  Random windows wrap circularly (a true chase has no "walls").
- **Random is a pure hash of (step, seed)** — no shared mutable state, every
  instance computes the identical result independently.
- **Sequence dropdown is rebuilt by name, not index** — when the JSON
  sequence file changes, `UpdateSequenceDropdownIfChanged` diffs the new
  sequence-name list against the last one, and if different, calls
  `SetParamElements(..., raiseEvent=true)` and re-finds the previously
  selected name in the new list (falling back to index 0 if it's gone) —
  this is what makes "the visual output doesn't change abruptly" when you
  rename/reorder/add sequences in the editor app while Chaser is running.
- Plugin unique ID (`"CHSR"`) stayed the same across every param-layout
  rewrite (v1→v2→v3) even though old saved values don't map sensibly onto
  new param meanings — any composition with an older Chaser instance needs
  it removed and re-added after rebuilding, same as a shader-reload caveat.

## Communication norms for this project

- The user writes in Slovenian; respond in whatever language they use.
- The user does the actual in-Resolume/in-browser testing and reports back
  with screenshots — after any shader/param change, tell them what still
  needs a remove/re-add vs. what now live-reloads (see above), and ask them
  to test and report back. Don't claim a fix works until they confirm.
- Prefer researching Resolume/FFGL-specific behavior (WebSearch/WebFetch:
  Resolume forums, resolume.com/support docs, and — as happened here —
  the actual competing product's own support docs when reimplementing its
  workflow) over guessing when the question is host-specific.
- Commit with detailed messages explaining the *why* behind shader/behavior
  changes, matching the style already established in `../SliceEdge`'s git
  history.

## Editor: saving, keys and the slice list (Phase 1 of the UX review)

Every edit writes the file Resolume plays, so the editor's failures are live
failures. What changed, and why each one is load-bearing:

- **`saveState()` checks `res.ok` and never throws.** It used to flash `Saved`
  on a 409/500 and turn a network error into an unhandled rejection, which also
  aborted `+ New` halfway (it awaits `saveState()` first). It now resolves
  `true`/`false`; a failure turns the pill into a sticky `Not saved — <reason>`
  that only the next successful save clears, and the 5 s ping retries the save
  once the server answers. Only the newest request may update the pill. The
  never-loaded guard moved into `saveAllowed()` unchanged — see "`saveState()`
  refuses to write a state that was never loaded"; it still returns before any
  request is made.
- **A pending debounced save is flushed on `pagehide`/`beforeunload`** with
  `navigator.sendBeacon` (`text/plain`; `server.py` parses the body whatever
  the type). Same `saveAllowed()` guard. Beacons are capped at 64 KB and the
  real payload is ~45 KB, so if projects grow past that the beacon is refused
  and that one last edit is lost exactly as before — the fix then is a smaller
  payload, not dropping the guard.
- **Keys (Sequence mode):** `←`/`→` step, `1`–`9` jump, `Space` play/stop,
  `Esc` stop (Phase 2 added more — see the next section); in Pixelmap `Esc` clears the selection. Ignored while typing and
  with ⌘/Ctrl/Alt held. Play also stops on any sequence, project or mode change
  — it used to keep ticking across all of them.
- **Only the eye hides a slice.** The whole row used to be the toggle, and a
  stray click hid a slice on the live wall.
- **Nested slices keep their labels.** When a smaller slice covers a slice's
  centre, its label moves to the first clear spot just inside its own edge
  (`uncoveredLabelSpot`); uncovered slices are drawn exactly as before.
- Mode button selected state was a specificity bug (`#modeBar button` beat
  `.mode-btn.current`). The export path box keeps `direction: rtl` for
  start-truncation but wraps the text in an LTR `<bdi>`, or `~/…` rendered as
  `…/~`.

## Editor: Live / Hold, undo, dialogs (Phase 2 of the UX review)

### Live / Hold: editing during a show without touching the wall

**It is a setting now, not a band.** The owner almost always works Live, so
the full-width LIVE/HOLD band went: Live / Hold is *Settings (gear) → Plugins
→ Hold edits until Publish* (`#holdToggle`; off = Live, the default). The
stored value is still `pluginMode` in `ChaserProjects.json` and
`setPluginMode()` is unchanged, so turning it off with held edits runs the
same `Publish & go Live / Keep holding` question; the toggle's change handler
re-renders afterwards so *Keep holding* puts the tick back. In Live only the
status line says `Live · Resolume plays "X"`. In Hold an amber chip
(`#holdChip`, `HOLD · edits held` / `nothing held` -- words, never a file
count) and Publish appear in the toolbar; Publish is mint only when the server
reports something pending and disabled otherwise. `#savedIndicator` and
`#pendingInfo` kept their IDs and are red chips in the toolbar, shown only in
their error states; the status line's `#saveState` is the quiet record of the
last save. `#liveModeBtn`, `#holdModeBtn`, `#signBand`, `#bandMessage` and
`#liveMessage` are gone (`#playsInfo` in the status line replaces the last).

Every edit used to reach `ChaserSequences.json` within 300 ms, and switching
project re-pointed every `Active (editor)` instance — so the editor could not
be used mid-show without the half-built sequence (or another wall's
sequences) flashing onto the LEDs. **Hold** fixes that; **Live** is the old
behaviour, unchanged.

- **The split is a `publish` flag on `POST /api/state`.** `false` writes
  `ChaserProjects.json` only (nothing typed is ever lost); the derived plugin
  files are written only on a publishing save. **Absent means publish**, so an
  older page or client behaves exactly as before. Every existing refusal (409
  on an empty list over a real one, 400s) runs before the flag is looked at.
- **One write path, one guard.** Hold, Publish and the beacon all go through
  `saveState()` / `flushPendingSave()` → `statePayload()`, which sets the flag
  from `publishing()`. No new path to disk exists, so the never-loaded guard
  in `saveAllowed()` covers all of it (`regress.js` §A asserts undo/Hold/
  Publish before load write nothing).
- **Mode persisted in `ChaserProjects.json` (`pluginMode`), not
  localStorage.** It describes the files on disk — whether the plugins' files
  lag the editor's — so it must read the same in the app and in any browser,
  and survive a relaunch together with them. localStorage is per origin and
  per WebView profile; the app and Chrome would disagree.
- **"Pending" is computed by the server, by comparing** what a publish would
  write with what is on disk (`pending_plugin_files()`, parsed JSON, including
  files a publish would prune). Not an edit counter: undoing back to the
  published state then correctly reads "nothing pending", and the answer
  survives a relaunch for free. `wanted_project_files()` is shared with
  `write_per_project_sequences()` so "what Publish would write" and "what it
  wrote" can't be computed two ways.
- **`publishedProject`** (also top level in `ChaserProjects.json`, kept by the
  server) is which project `ChaserSequences.json` actually holds. In Hold the
  open project and the played project can differ, and the status line says
  `Resolume plays "X"`. Publish writes the *open* project into
  `ChaserSequences.json`, same as Live would.
- **Leaving Hold publishes by definition**, so it asks (`Publish & go Live` /
  `Keep holding`), after first flushing a pending held edit so the count in
  the question is the server's real answer.
- **A server too old for Hold is detected and shouted about.** `static/` is
  served per request, so new JS reaches the user on ⌘R while an old
  `server.py` process may still be running — and that one ignores the flag and
  publishes everything. A held save whose response lacks `published: false`
  sets `holdUnsupported` and a red toolbar chip says Hold is NOT working; quitting
  and reopening the app restarts the server. A Hold that silently doesn't hold
  is worse than none.
- Delete project / untick "In plugins" in Hold: the derived file is pruned on
  Publish, not immediately — it is listed as pending until then.

### Undo / redo

Snapshot-based: the document is plain JSON already, so an undo step is
`JSON.stringify({ a: activeIndex, p: state.projects })` from before the edit.
No per-operation inverse to get wrong.

- **Changes are noticed where they are saved.** `scheduleSave()` and
  `saveState()` both call `noteUndoableChange()`, which pushes the previous
  snapshot only when the document actually differs. Every mutation in the
  editor already ends in one of those two, so nothing has to opt in — and a
  new feature that forgets is still covered. A no-op (moving an empty step
  among empty steps) adds no step.
- **Grouping.** A paint-drag opens a gesture (`beginUndoGesture` /
  `endUndoGesture`): one stroke, including the step auto-advance appends, is
  one undo. Inspector edits coalesce by key (`pm:<scope>:<field>:<targets>`)
  within 1.5 s, because a colour picker fires on every pixel of a drag.
- **Not undoable, on purpose:** selection, current step, Play, Live/Hold —
  navigation, not edits.
- **Switching project in the dropdown clears the history.** The snapshot
  includes which project is open, so an undo reaching back past a switch would
  switch project too — which in Live repoints every plugin. New/delete project
  *are* undoable (that is their exact reverse).
- **Anchors after an undo.** The snapshot carries its own anchors, so a
  restore is consistent by construction; `repairAnchorsAfterRestore()` still
  re-captures any sequence whose anchors don't line up with its steps, but
  leaves matching ones alone — anchors deliberately describing an older layout
  (a remap declined at Refresh) are what `⟳` resolves against later. Every
  new step operation (insert, duplicate, move, delete) calls `captureAnchors`
  like the old ones.
- An undo goes through `scheduleSave()` like any edit: debounce, guard and the
  Live/Hold rules all apply.
- 100 levels (~30 KB per snapshot on the real data, so ~3 MB worst case).

### ⌘Z in the app: WKWebView gives the page the key first

The native Edit menu has Undo/Redo with ⌘Z/⇧⌘Z, so the worry was that AppKit
swallows the key before JS sees it. **It doesn't** — verified with a probe app
(`scratchpad/keyprobe/`) that posted ⌘Z/⇧⌘Z into a WKWebView under exactly
that menu: the page always got both keydowns; with `preventDefault` the menu
action never ran, without it the menu ran afterwards (WebKit resends unhandled
key equivalents). So the keydown handler alone is enough, and there is never a
double undo.

What *was* dead was a **mouse click** on Edit > Undo: it sent `undo:` to
WebKit's own (empty) undo manager. The menu items now target the app
delegate's `editorUndo:`/`editorRedo:`, which call
`window.chaserEditor.menuCommand()`. The page answers `native` when a text
field has focus (or the editor isn't loaded), and the app then sends the
ordinary `undo:` down the responder chain — so typing in the inspector or a
dialog keeps its own text undo, also via ⌘Z, which the page deliberately does
not `preventDefault` in a text field. `probe2.m` checks all three paths.

The binary was rebuilt exactly as `install.sh` does (same clang flags, ad-hoc
`codesign` of a bundle copy, `CodeResources` identical) and moved into
`Contents/MacOS/` with a same-directory rename, so a running instance keeps
its old image and the new one takes effect on the next launch.

### alert / confirm / prompt are in-page dialogs now (`static/dialog.js`)

`uiAlert` / `uiConfirm` / `uiPrompt` — one small promise-based modal, the
same in the app and a browser, that doesn't freeze the page (Play kept
stalling behind a native sheet). **Semantics are the native ones exactly**,
because every call site was written against them: prompt OK returns the text
(`''` included), Cancel/Esc returns `null` — never `''`; confirm returns a
boolean. Set Folder depends on that distinction. Enter = OK (except on a
focused Cancel), Esc = Cancel, Tab is trapped, backdrop clicks answer nothing,
and requests queue rather than stack.

- **`isDialogOpen()` gates every editor shortcut.** Without it, Delete with
  focus on the dialog's OK button deleted a step behind the dialog.
- **Call sites re-check after the await** (`project() !== p`, the sequence
  still at that index): the question is now asynchronous, so the world is
  re-validated before acting on the answer.
- **The WKUIDelegate alert/confirm/prompt methods stay.** `init()` falls back
  to native `alert()` when `dialog.js` itself is the file that failed to load
  (it is in `missingDependency()`), and they are a safety net for anything
  that still calls the natives. `runOpenPanel` is needed regardless.
- `regress.js` stubs `uiPrompt`/`uiConfirm`/`uiAlert` with the same answers it
  used to give `window.prompt/confirm/alert`, and now also asserts that + New
  actually reached its prompt in §A — otherwise "no POST" could pass because
  the button died instead of because the guard held.

### Smaller things found while testing

- **The canvas hit test was off whenever the step bar grew a scrollbar.**
  `resizeCanvas()` ran only on window resize, and `canvasPoint()` assumed the
  backing store is exactly `devicePixelRatio` × the CSS size. A long sequence
  gives the step bar a horizontal scrollbar, the canvas loses ~26 px of
  height, and clicks near the bottom edge missed their slice entirely.
  `canvasPoint()` now uses the real `canvas.width / rect.width` ratio and a
  `ResizeObserver` on the canvas calls `resizeCanvas()`.
- Play is `requestAnimationFrame`-driven; `previewGate()` is
  `ChaserPlugin.cpp`'s `SliceGateAtStep()` + `HitGate()` line for line (hold
  `echoes` steps fully, then Sustain/Release -- or, since Phase B, the selected
  envelope's samples -- over one final step, look-back capped at the sequence
  length). Change one, change the other. Preview fields and the auto-advance
  tick are per-viewer conveniences in localStorage, never in the document.

## Hidden slices (the editor's slice list)

The Sequence Editor's sidebar lists every slice with a visibility toggle.
Hiding a slice writes its name into a top-level `"hiddenSlices"` array in
the same `ChaserSequences.json` the plugins already watch, so no new file
or reload mechanism was needed.

All three plugins (Chaser, Bumper, Random) drop hidden slices from their
slice list **entirely** before anything else happens. That matters for more
than just "don't light it": the shader's point-in-quad test is
first-match-wins, so with overlapping slices the topmost one always won and
the one underneath was unreachable. Removing a hidden slice from the list
takes it out of the hit test too, which is exactly why this feature was
asked for.

- `Random` has no sequences of its own but still parses this file (via its
  own copy of `SequenceFileParser`) purely for the hidden list -- a slice
  hidden in the editor must be hidden for every plugin, not only the
  sequence-driven ones.
- Hiding is **purely a visibility flag and must never edit the sequences.**
  The first version also stripped the hidden name out of every step, which
  meant "Hide all" silently wiped every sequence the user had built and
  unhiding could not bring them back -- it destroyed real work before it
  was caught. It was never needed either: the plugins filter hidden slices
  out of their slice list, so a hidden name sitting in a step is simply
  never looked up. Hiding has to be fully reversible.
- **"Hide all" draws the wall black (Chaser, 2026-12-13).** With every loaded
  slice hidden the filtered list was empty, and `chaser.frag`'s deliberate
  `SliceCount == 0` "nothing loaded" fallback then passed the whole clip
  through -- the opposite of what hiding asks for. Chaser now uploads one
  never-hit column (a 1 px quad off the canvas, opacity 0) and sets
  `SliceCount 1`, the same trick as Random's empty View; no shader change.
  Zero slices *loaded* still passes through. The transition is logged once
  each way: `all N loaded slices are hidden in the editor; the wall is drawn
  black`, then either `N slice(s) visible again` or, if the slices went away
  instead (0 loaded), `no longer all hidden -- no slices are loaded now, the
  clip passes through unmasked`. The status file carries `allHidden`.
  Bumper, Random, Outliner, Delayer and the other slice plugins got the same
  hide-all fix in their own copies of the filter.
- Hidden slices are drawn in the editor as a dashed **outline with no
  fill**, in a first pass underneath the visible ones. Both details matter:
  a hidden slice is typically a large one covering the whole stage (that is
  usually *why* it is being hidden), so filling it -- or drawing it after
  the visible slices -- paints straight over everything underneath and
  hiding it appears to do nothing.

## Pattern generators in the editor (PINGPONG / ODD-EVEN / CENTER OUT / RND)

The reference product's `BlinkyBlink | RND | PINGPONG | ODD/EVEN | CENTER
OUT` row is **not a set of plugin features** — those are just *sequence
names* the user generated in its companion app, and the plugin only plays
whichever one is selected. That is why none of this touches the plugins:
they stay dumb players, and the generators live entirely in
`SequenceEditor/static/app.js`, writing ordinary steps into ordinary
sequences.

The original builds them with a **Factory** (auto-clusters slices into a
grid from their centre points, then applies Direction / Block / Modulo /
Flip / Mirror / Shuffle) and with **Fill / Fill Ping-Pong / Clear** buttons
in the step bar.

What's implemented here, and why it's shaped this way:

- **Ordering-based, never grid-based.** Sorting the visible slices by centre
  X, centre Y, distance-from-wall-centre, or at random covers every pattern
  offered (`buildSteps`). Only whole-row / whole-column sweeps would need a
  real grid, and auto-clustering an irregular wall of differently sized
  panels into rows and columns is the one part that would be fragile here --
  so it is deliberately out of scope. Confirmed with the user before
  building. If it's ever wanted, add it to `buildSteps` rather than
  reintroducing patterns into the plugin. **The grid arrived in Phase B as the
  Factory**, deliberately *beside* `buildSteps` rather than in it: the
  generated block keeps running on `buildSteps` unchanged (see "Editor:
  Phase B" → Factory).
- `modulo: N` puts the slice at ordered index `i` into step `i % N`, which
  is exactly what makes ODD/EVEN (`modulo: 2`) — same trick the original
  documents for its Modulo control.
- Ping-Pong uses a period of `2N-2`, so the there-and-back cycle has no
  duplicated step at the seam and loops cleanly. `N <= 1` falls back to a
  plain repeat to avoid dividing by zero.
- Generators read **visible slices only** — a hidden slice must never end up
  in a generated sequence, which is the whole point of hiding.
- Wall centre is the **mean of slice centres**, not the bounding-box middle,
  so one far-flung slice can't drag the perceived middle away from where the
  mass of the panels is.
- `Clear` is the only deliberately destructive control in the step bar and
  asks for confirmation first — after "Hide all" once silently destroyed the
  user's hand-built sequences, destructive-by-default is not acceptable here.

**These started as buttons that created a sequence per click; they are now
automatic and invisible in the editor.** See "Generated patterns are not
listed in the editor" above for the current arrangement and the two
constraints it imposes (stable leading block, seeded RND). The `buildSteps` /
`repeatSteps` engine described here is unchanged — only who calls it, and
when, changed.

## Editor design system (Resolume Arena's language)

The editor is drawn in **Resolume Arena's own design language**, on the
owner's request, so it sits next to Arena during a show as if it were part of
it. This replaced an earlier "photoluminescent wayfinding" world (red LIVE /
amber HOLD band, Barlow, phosphor green). The evidence is Arena's own: its web
remote's stylesheet (`/Applications/Resolume Arena/rest/example/static/css/main.*.css`)
and Arena 7 screenshots. The system is recorded in `SequenceEditor/DESIGN.md`
(+ `.impeccable/design.json`); the direction contract is
`SequenceEditor/.impeccable/surfaces/static-index-html.md`. Those files are
scoped to the editor -- the rest of this repo has no web UI.

- **Tokens live in `:root` in `style.css`**, named after Arena's roles: black
  ground, `#1a1a1a` panels 2 px apart (Arena separates with black, not grey
  lines), `#1d1d1d` rows on 1 px black separators, `#2a5345` group header
  bars, `#3a3a3a` buttons (`#50504f` hover), `#080808` fields, `#0f0f0f`
  context menus, `#202020` modal. Secondary/tertiary inks are measured ≥4.5:1
  on the grounds they sit on (`--ink-3` is `#939393`, not Arena's lighter
  greys, for that reason; the selected panel tab is `#3a6b5a`, a darker
  `#4d8c75`, because white on Arena's own teal is 3.5:1).
- **One colour, one meaning still holds**, with Arena's meanings: **mint
  `#80ffd2` = on / current** (a lit slice, the current step / mode / row /
  segment, a toggle that is on, Publish when something is held, Play while
  playing) -- never a plain action: Export PNG (`button.primary`) is a normal
  button with a bold word and a mint pictogram, because a mint fill beside the
  Map segments read as one more selected choice; **teal = structure** (header bars, the selected panel tab, group
  labels, the share-lit bar in a step cell), never a state; **amber = Hold
  and "not yet"** (the Hold chip, *Source changed*, the Monitor's *Check*);
  **red = failure or destruction** (*Not saved*, *Hold is NOT working*,
  Delete / Clear / Overwrite); **white = selection on the canvas** (lasso,
  boxes, Directions, Factory borders, envelope anchors, step-copy marks),
  because mint there already means lit. The Monitor playhead is plain light
  ink in a different shape (inset ring with a dark gap; a bar under the step
  cell). Colour names in the phase notes below (phosphor, cyan, red LIVE)
  predate this and map to mint / white / gone.
- **The canvas mirrors the tokens in `STAGE` in `app.js`** (the canvas can't
  cheaply read CSS variables every frame) -- change them together;
  `DIR_STAGE` in `directions.js` likewise. Lit vs unlit differs hugely in
  lightness and the label flips weight as well as colour. Unlit edge `#666`
  is 3.7:1 on the black canvas. The pixelmap preview's selection outline is
  white over a black keyline (`renderPixelmapPreview`, preview only);
  `drawPixelmap` and `SLICE_DEFAULTS` are untouched.

**Live / Hold is a setting** (Settings gear → *Hold edits until Publish*),
not a band -- see "Live / Hold" below for the change. In Live nothing is
shown but the status line; Hold adds an amber chip and Publish to the toolbar;
the two failures are red chips there (`#savedIndicator`, `#pendingInfo`)
with short fixed words (`Not saved`, `Hold NOT working`) so they never
truncate, and the full reason in the status line and the tooltip.

**Chrome split by how often it is touched.** One 34 px toolbar (wall,
source, state chips, Undo/Redo, Keys, Monitor, Settings), a vertical mode rail
(it exists because five tabs do not fit at 900 px), the right panel, the step
bar or the Pixelmap map bar, and a 22 px status line. Project admin
(new/rename/delete/offer-in-plugins) is behind the `⋯` menu. Menus close on
an item click, an outside click or Esc (`closeMenus`); an Esc that closes a
menu is swallowed in the capture phase so it does not also stop Play. A menu
row that is a setting (Hold, Offer in plugins) is a checkbox in a label, not
a button, so a click keeps the menu open. When the toolbar is full the source
group gives way first (capture time, then the select), then the words of
Undo/Redo/Keys/labels (≤1180 px; each keeps its `aria-label`); the state
chips keep at least their first words and the full sentence in the tooltip.
Nothing wraps or scrolls sideways down to the app's 900 × 600 minimum
(`ChaserEditorApp.m`).

**The step bar is a score.** Each step is an Arena column header: its number
and a teal bar whose length is the share of the *visible* wall it lights
(minimum a sliver); empty steps are dashed; the current step is mint with a
notch above it. Only `#stepScroller` scrolls, so Play and Add never leave the
screen. The current step is centred by setting the strip's `scrollLeft`
directly -- **not** with `scrollIntoView()`, which also scrolls every
ancestor, including the `overflow: hidden` body: at 900 px that shifted the
whole window sideways with no scrollbar to bring it back. Same for keeping
the current sequence in view in the sidebar. `renderStepBar()` has to run
after anything that changes step contents or visibility, and writes
`Step 21 / 44` into the tools row (`#stepPosition`).

**The readout** (`#stageReadout`) names the current step's lit slices and the
slice under the pointer -- on a small window the only place a thin slice's
name appears.

**Segmented choices.** A short option list is drawn as Arena draws an option
parameter while it fits: equal segments, the chosen one mint. The inspector
renders them itself (`buildWidget`, ≤5 options, ≤26 characters in all); the
preview's steps per beat and the Map choice use `segmentSelect()` in
`app.js`, which keeps the real `<select>` hidden in the DOM (same ID,
listeners and value) and wraps that one element's `value` setter so a value
set from code repaints the segments. It is called *after* the
`.menu-panel button` close-on-click loop on purpose, or a segment inside the
preview popover would close it. Without a real DOM (the `regress.js` stub) it
does nothing.

**Inspector.** Arena's panel tabs (*Slices* / *Project*), group header bars
with the disclosure triangle, parameter rows with a right-aligned label
column. Groups are `<details>` with open state in localStorage
(`chaserEditor.inspector`), a "N changed" badge that shows even when closed,
and help behind `ⓘ`. The schema in `PIXELMAP_SCHEMA` is UI-only; the 51 keys
are unchanged.

**Type and icons.** Noto Sans, Arena's face, 13 px body, 12 px controls and
row labels, 11 px meta, weights 400/600/700, tabular numerals for counts and
steps, no display type. It is inlined as `data:` URIs in `static/fonts.css`
rather than shipped as `.woff2`, because `server.py`'s `STATIC_TYPES` is
built at import time -- a new file type would 404 on a server process that
predates it (the same trap as "Static files are resolved per request") --
and the app must work offline at a venue. Pictograms are one SVG sprite in
`index.html` (one 1.75 stroke; the disclosure triangle is the one filled
shape), used via `iconHtml()`; every icon-only button carries an
`aria-label`.

**Accessibility floor:** a 2 px mint focus ring (ink on something already
mint) on every control -- and on dialog buttons even after a mouse click,
because the focused button is what Enter answers (Cancel on a destructive
question), and `:focus-visible` alone hid it after a click -- `aria-pressed` on mode tabs, segments, toggles and
inspector tabs, `aria-current` on the current step and sequence, `aria-live`
on the save state, the Hold chip and the status line, checkboxes drawn as
Arena's square toggles but still real checkboxes, `prefers-reduced-motion`
honoured.

**Critique.** Impeccable critique after the build: 30/40 (the wayfinding
design scored 32). Fixed from it: failure chips shortened with the reason in
the status line, Refresh/Source changed no longer clipped, Export PNG no
longer mint, the dialog's focused button always marked, the status line 12 px
with the mode word in bold ink, header hovers on `#3a6b5a`, the Settings help
at 12 px, a how-to line in Directions while nothing is selected. Left as is,
on purpose: the current list row stays a full mint fill (a side stripe is the
spec's alternative, but a one-sided bar is a banned pattern and Arena's own
current column is a fill); the detector's cramped-padding hits on 24 px
header bars and 28 px rows are text centred by `min-height` +
`align-items`, not padding.

**Testing note.** Checked against a scratch HOME on port 8797 (never 8765):
`scratchpad/rstyle/cdp/capture.mjs` (headless CDP) shoots every mode plus
Settings, Keys, Monitor, preview, Hold, a dialog and the worst case of both
red chips at 1440 × 900, 1280 × 800, 1060 × 800 and 900 × 600 and asserts no
sideways overflow; `export.mjs` exports all 24 maps from the old and the new
build for the byte-identity check. `regress.js` needed no change: it reaches
the Hold warning through `#pendingInfo`, which kept its ID.

## Editor: Phase A (box select, step copy, zoom, LED wall, export dialog)

All in `SequenceEditor/static/` plus one read-only endpoint in `server.py`. No
FFGL code, no new file on disk, no change to either JSON file's shape.

### Every new edit goes through the old write path

Box select, drag/multi copy, the step-count field, `⌥→`/`⌥←` and `⌘V` all
end in `scheduleSave()` (directly or via `afterStepEdit()`), so the
never-loaded guard, Live/Hold and undo cover them with no code of their own.
Each one mutates first and calls `captureAnchors()` (see "Position anchors");
a gesture that writes in several places (a box that also auto-advances) wraps
them in `beginUndoGesture()` / `endUndoGesture()` so it is **one** undo step.
`regress.js` §D1 puts real projects in memory with `stateLoaded` still false,
runs every new mutation, asserts the edits happened in memory and that **no**
POST or beacon went out; §D2–D7 assert one undo step each, anchors lining up,
and that the export asks `/api/pixelmap/check` before any `/api/pixelmap` and
never touches `/api/state`.

### Box select: centre-inside, modifiers at release, ⌥ hides as a group

- **A slice is caught when its centre is in the box**, the Pixelmap lasso's
  rule. Intersect would catch the big slice the box was dragged across.
- **Modifiers are read at release** (`boxActionFor()` on the `mouseup`), and
  a modifier pressed mid-drag updates the readout live. Precedence when
  several are held: `⌥` > `⌘/Ctrl` > `⇧` > none.
- **No modifier switches each slice individually**; it is the only box action
  `⇧` (on) and `⌘` (off) can't already express.
- **`⌥` hides as a group**: if any caught slice is visible they are all
  hidden, otherwise all shown. Flipping each slice would, over a half-hidden
  region, show one half and hide the other on the live wall. Hidden slices are
  caught only by `⌥`. Hiding still never edits a step (`regress.js` §D3
  asserts it).
- A box that only lit slices auto-advances, like a paint stroke that only
  lit slices, inside the same undo step.
- The drag tool used for testing does not pass `⌥` to mouse events. The `⌥`
  path was checked with synthetic events carrying `altKey`; a real `⌥`-drag in
  the app is still worth one manual try.

### Step copy: mouse events, not HTML drag-and-drop

The hold timer (500 ms → every n-th step) and the arcs need the pointer
continuously, and the window-level file-drop handler (which must swallow every
file drop) stays out of it. A copy **replaces** the target; dragging left
copies back towards the start. Arcs are drawn only to targets visible in the
strip; ones to scrolled-away steps were long diagonals across the sidebar,
and the readout already lists every target. A drag that copies nothing keeps
its click, so a sloppy click (more than 5 px, released on its own cell)
still selects the step. Keyboard alternative: `⌘C` / `⌘V` (in memory, and
only when no page text is selected, so `⌘C` on help text still copies text).

### Zoom & pan: a view on top of the fit, never stored, never exported

`transform = fit * zoom + pan` (`viewTransform()`), one view per mode, reset
on project / map / Refresh. Everything that turns the mouse into a slice
already read `transform`, so hit-test, paint, box, lasso and labels work at
any zoom with no changes. Not saved anywhere: zoom is how you look, not part
of the wall.

- **Space is now tap-to-play, hold-to-pan.** Play fires on `keyup`, and only
  if no drag happened while it was held. Middle-button drag pans too.
- A mouse-wheel notch (|delta| ≥ 50) is a fixed 1.25× step; a pinch's small
  deltas zoom continuously. Scaling the notch by its delta made 6 notches
  1800%. WebKit (the app, Safari) delivers a pinch as `gesture*` events,
  Chrome as ctrl+wheel; both are handled, and ctrl+wheel is ignored during a
  WebKit gesture so it can't double-zoom. The `gesture*` path is untested in a
  browser here (Chrome never fires it).
- **The corner controls (`#canvasTools`) are the one cited exception to "the
  canvas is the work"**: asked for by the owner, small, and about how the wall
  is looked at. `fitRect()` keeps the wall clear of them **at fit** by
  reserving a strip along the bottom or the right, whichever leaves the wall
  bigger. Without it a height-bound wall ran under the controls and its corner
  slice was covered.

### Pixelmap export is byte-identical, and a trap found proving it

The export path never reads `transform`; `drawPixelmap` and its helpers are
textually unchanged (same md5 over the whole renderer block). Verified by
exporting all 24 maps (12 projects × Input/Output) from a scratch copy, with
the pre-Phase-A code on one port and the new code on another: **all 24 PNGs
byte-identical** when the preview has drawn at the same scale.

**The trap:** the exported PNG's **logo pixels** depend on the scale the
**preview** last drew that logo bitmap at. It looks like Chrome's
decoded-image cache, though that cause was never pinned down. Zooming the
preview to 310% and then exporting changed 10 of 24 files, all only inside
the logo (identical by eye, up to ~110/255 on edge pixels). The **original**
code, with its canvas enlarged to 2400 × 1800 before exporting, produced
exactly the same 10 changed hashes. So this is pre-existing, not Phase A:
the old code's export also varies with window size. `fitRect()`'s chip
reserve moves the preview scale a little too; with the original fit patched
back in, the new export matched the baseline byte for byte. A byte-identity
test must hold the preview's logo scale constant. A real fix would draw the
export's logo from a freshly decoded bitmap (`createImageBitmap`); not done,
because that by definition changes the PNG.

### Export dialog: ask before overwriting

`POST /api/pixelmap/check {folder, names}` → `{exists[], nextVersion,
displayFolder}`. It only stats files; names are reduced to their basename and
must be `.png`, the same as the save itself. It is a POST because a folder
path doesn't belong in a URL. `nextVersion` is the smallest N ≥ 2 free for
**every** file, so one export is one version. The unversioned file counts as
v1. If the server is too old to answer (a stale process, see "Static files
are resolved per request"), the dialog says *not checked* and greys out the
version option instead of calling the files new. `uiDialog()` in `dialog.js`
is a confirm with an extra `body` node; its Tab trap now covers whatever
controls the body brings.

### LED wall and the reclaimed height

- Unlit slices: fill `#222c27` with a faint screen-space dot matrix
  (`unlitPanelFill()`, texture rather than real pitch, so it does not scale
  with zoom), edge `#5a6a61` = 3.5:1 against the canvas ground (it was
  `#3a4640`, exactly 2.0:1). Hidden slices keep the dashed outline, drawn
  underneath. `STAGE` in `app.js` mirrors these; it is the canvas, not the
  chrome palette.
- Slice names: Always / On hover / Off, localStorage `chaserEditor.labels`
  with try/catch, like the other per-viewer settings.
- The readout moved into the tools row (`flex: 1`, ellipsis), giving the
  canvas 32 px at every size (1440×900: 626→658, 1280×800: 526→558,
  900×600: 326→358, measured headless). To leave it room, the step tools drop
  their words at ≤1320 px (pictogram plus `aria-label` stay). At 1280 the
  readout has 542 px. Nothing wraps or scrolls sideways down to 900×600. The
  Keys panel got taller and now scrolls (`max-height`) instead of running off
  the top of a 600 px window.
- Downbeats (steps 1, 5, 9 …): a 2 × 5 px tick above the cell and a 7 px gap
  before it. Spacing and a mark, because all four signal colours are taken.
  Drag-to-copy marks are cyan (selection): until release they are where the
  copy *will* go, not anything lit.

`scratchpad/phaseA/capture.mjs` (headless Chrome over CDP, ports 8798/8799
only) produced the layout numbers above.

## Editor: Phase B (Views, Factory, Envelopes)

The editor side of the plugin work in "Envelope and View" above. All in
`SequenceEditor/static/` (new `factory.js`, `envelopes.js`) plus two small
`server.py` changes. The plugins' file format was fixed before this started;
the editor writes exactly that.

### File formats

```
ChaserProjects.json (editor)                 every derived plugin file
{ activeProject, pluginMode, publishedProject,   { sequences, hiddenSlices,
  envelopes: [ { name, points: [                   views:     [ {name, slices} ],
      { x, y, in:[dx,dy], out:[dx,dy], smooth }    envelopes: [ {name, samples[256]} ] }
  ] } ],                                  <- global, top level
  projects: [ { ..., hiddenSlices,
      views: [ { name, slices } ],        <- per project; slices = VISIBLE
      sequences: [ { name, steps, anchors,
          factory: { preset, direction, flipX, flipY, block, modulo,
                     mirrorX, mirrorY, pingPong, shuffle, seed,
                     grid: { x:[...], y:[...] } } } ] } ] }
```

- **Views are stored in the plugins' own shape** (`slices` = the visible
  ones), so `pluginPayload()` copies them and nothing translates. All is not
  a stored view; it is `hiddenSlices`, unchanged in meaning and on disk.
- **A new slice (Refresh) is visible in All and in no custom view** -- falls
  straight out of "store what is visible": nobody hid it, nobody added it. A
  view built for the left wing must not quietly grow a centre slice.
- **Envelopes are sent once per save, not per project.** The editor posts
  `envelopes` (its own curve form, written top level into
  `ChaserProjects.json`) and `pluginEnvelopes` (`[{name, samples}]`), and
  `server.py`'s `merge_plugin_envelopes()` puts the samples into
  `ChaserSequences.json` and every per-project file *before* anything is
  written or diffed, so Hold's pending list and Publish see the same files.
  Repeating ~2 KB per curve inside every exposed project's payload would push
  the pagehide beacon past its 64 KB cap (the real payload is already ~45 KB),
  and a refused beacon silently loses the last edit.
- **A save without the `envelopes` key keeps what is on disk** (only an
  explicit list, empty included, replaces it). The server answers
  `envelopes: true`; a page talking to a server process that predates this
  turns the save pill into a sticky `Not saved — the server is too old to keep
  envelopes`, the same trap and the same answer as "Hold is NOT working".
- **Samples are rounded to 4 decimals** and clamped to 0..1 (the plugins clamp
  too). Verified through the real parser: a derived file fed to
  `Chaser/src/SequenceFileParser.cpp` (`scratchpad/phaseBed/parser/rt.cpp`)
  parses all views and envelopes, and C++ `SampleEnvelope()` equals the
  editor's `sampleEnvelopeAt()` to the printed 6 decimals at every t tried;
  the file's samples equal the editor re-sampling the stored curves.
- **The generated block is byte-for-byte what it was.** `PRESETS` /
  `buildSteps` are untouched, and `isHiddenName( name, forProject )` with a
  project always means All -- so looking at a custom view in the editor can
  never change what the plugins' Pattern list plays. Checked on a scratch copy
  of the real data: every project's generated block equal before and after.

### Views

- **Active view is navigation, not document**: `state.activeView`, never
  saved, never undone, back to All on a project switch. Creating, renaming,
  reordering, deleting and toggling slices in a view *are* document edits and
  go through `scheduleSave()` like everything else (undo, Hold, the
  never-loaded guard).
- **Without `forProject`, `isHidden()` means the active view**, so the slice
  list, the canvas (slices outside the view are drawn dashed like hidden
  ones, and leave the hit test), box ⌥-hide, the step fill bars, the Factory
  and the lasso all follow it with no code of their own.
- **Pixelmap ignores views** (`activeViewObject()` returns null there; since
  2026-12-08 it has its own, see "Editor: Views page and the first click"):
  `drawPixelmap` filters with `isHidden()`, and the exported PNG must not
  depend on which view the slice list was left on.
- **Hiding in a view never edits a sequence** (the "Hide all" wipe rule).
  Instead a sequence lighting slices the view leaves out gets an eye-off
  pictogram + count on its row, and the readout names them for the current
  step. In All this counts hidden slices -- accurate (those steps light
  nothing there), and never an error.
- **"All" is reserved** as a view name (the plugins' entry 0) and names are
  unique. Rename and delete say that plugin instances pinned to the old name
  fall back to All -- avoid needless renames.

### Factory (`factory.js`)

Copied from the reference's own documentation
(hybridconstructs.com/support/chaser/factory), where it was specific: grid by
centre points, drag / delete / ⌥-drag-to-copy borders, settings saved per
sequence, hand edits kept until a setting is touched again, Mirror = "mirrors
each step across the grid's center", Shuffle = "randomly reorders the current
steps". Decided here, where it was not:

- **Clustering is 1-D per axis with a gap of half the MEDIAN slice extent**,
  relative to slice size so any resolution clusters the same, and robust to a
  row whose slices sit a few pixels out of line (the reference's own example
  of the default grid going wrong). On HalaTivoli it gives 3 × 4 -- the thin
  pillars and wide panels share columns -- which is exactly what the
  draggable borders are for.
- **Grid stored normalised to the layout bounds**, like the anchors, so a wall
  moved as a unit keeps its grid. A sequence that never had a factory shows
  the defaults over a fresh auto grid and saves nothing until a setting is
  touched.
- **Horizontal = row by row (reading order), Vertical = column by column**,
  one slice per step; Row / Column light a whole row / column per step;
  Random = every slice once (seeded, Re-roll changes the seed); **Centre out**
  was added because CENTER OUT had to be expressible, and either Flip turns it
  outside-in. Ping-pong was added for PINGPONG. Block and Modulo are
  `buildSteps`' rules (group i → step i mod N).
- **The 8 built-in patterns are Factory presets that call the real
  `PRESETS[].build()`**, not grid approximations of them: L-R by pure centre-x
  and "Vertical" over a grid are different orders on any multi-row wall, and a
  preset that played something else than the Pattern list would be a lie.
  While `preset` is set the settings shown are its nearest grid equivalent;
  touching any of them clears it and continues as a custom factory from there.
  `regress.js` §E7 checks every preset equals the plugins' generated block.
- **The first setting touched on a hand-built sequence asks** ("Replace
  steps", Cancel focused) -- ⌘Z would bring them back, but on a live wall the
  wrong steps would already have played. An empty sequence just fills.
- Every regeneration calls `captureAnchors()`; one setting = one undo step; a
  border drag is one gesture. Delete/Backspace in Factory removes the selected
  border and never a step (app.js's step keys stand aside there).
- In Factory the slices are labelled with the step numbers that light them:
  order is what is being designed there; the readout still names slices.
- ⌥-drag on empty canvas draws a new border, its direction picked by the drag
  (down = a column border). The drag tool used for testing does not pass ⌥,
  so both ⌥ paths were checked with synthetic events carrying `altKey`.

### Envelopes (`envelopes.js`)

- **Cubic Bezier anchors with in/out handles; the curve on screen is drawn
  from the 256 samples**, not from the Bezier, so a handle that overshoots
  0..1 shows the clamp the plugins apply. What you see is what plays.
- **Monotone in x by construction**: `segmentControls()` clamps the handles'
  x so x0 ≤ x1 ≤ x2 ≤ x3 per segment (then x'(t) ≥ 0), and sampling inverts
  x(t) by bisection. Drawing and sampling share that function. Out handles
  can only point forward, in handles back.
- **Double-click insert splits the segment with de Casteljau**, so adding an
  anchor does not move the curve (regress §E5: max difference 0).
- Endpoints are fixed at x = 0 and 1 (drawn as bars; only their level
  moves), cannot be deleted, and the numeric Time field is disabled for them.
  Anchor drags snap to 0.05 (⌘/Ctrl lets go), ⇧ locks an axis, ⌥ on a handle
  sets `smooth = false` for good; Make linear puts both handles a third along
  the chord and makes both ends corners.
- **Envelopes are global and in the undo snapshot** (`e` next to `a`/`p`);
  switching project still clears the history, as before.
- **Starter curves only when the key is absent.** A file without
  `envelopes` (every file before Phase B) gets Linear fall / Punch / Slow fade
  / Double flash; an empty list stays empty -- deleting them all is a choice.
  "Linear" is reserved (the plugins' entry 0).
- **Preview parity**: `previewGate()` now calls `hitGate()`, HitGate() in
  JS: hold → 1, then `t` through one final step is Sus/Rel or
  `sampleEnvelopeAt(samples, t)` (SampleEnvelope() line for line), and **0
  after that step** even when a curve ends above 0. `regress.js` §E6 compares
  it with an independent re-derivation over 13 040 cases: bit-identical. The
  preview's Env selector greys Sus/Rel out, like the plugins hide them, and
  is remembered by name in localStorage (per viewer).

### The mode rail

Four modes no longer fit the work bar as tabs at 900 px, so Sequences /
Factory / Envelopes / Pixelmap moved to a rail down the left (pictogram over
word, current inverted) -- see DESIGN.md → Mode Rail. One body class per mode
(`sequences-mode`, `factory-mode`, `envelopes-mode`, `pixelmap-mode`) is the
whole switch; `pixelmap-mode` kept its name. Factory keeps the step bar (so
Play and the step tools work there); Envelopes has its own canvas
(`#envCanvas`) and no bottom bar.

**Load order matters now**: `factory.js` and `envelopes.js` load *before*
`app.js`, because `init()` (at the end of app.js) checks them in
`missingDependency()`; they therefore only touch app.js's top-level names
(`canvas`, `state`, `STAGE`, …) inside handlers, never at load -- the Factory
canvas listener is bound by `getElementById( 'stageCanvas' )` for that reason.

### Phase A follow-ups done here

- Destructive dialogs (OK label `Delete…` / `Clear…` / `Replace…`) open with
  **Cancel focused**; Enter on it means Cancel. Checked in Chrome with a real
  Enter key.
- Hidden slices sharing a centre no longer print their names on top of each
  other ("SlSlice1"): the hidden pass passes the labels drawn so far, and a
  clashing label moves to a clear spot just inside its own edge or is left
  out. Checked on SM26 (Slice / Slice 1 share a centre).
- Names: on hover draws the name in a tag up and to the right of the pointer
  (flipped at the edges), not on the slice under the cursor.
- A fast paint stroke walks the segment between two mousemove events in 3 px
  steps, so it lights every slice it crossed (one jump from Slice 2 to Slice 5
  lit 2, 3, 4, 5).
- The export button reads **Overwrite** / `Export N, overwrite K` when files
  are already there, and follows the version tick live.
- `.step-count .unit` on the current sequence row is `ink-2` (ink-3 measured
  4.49:1 on that row's ground).
- The detector's off-system values became named tokens in `:root` and in
  DESIGN.md (selection ground, band well, the Publish insets, the current
  step's fill shades, the failure stamp's ground and ink, the 1 px hair
  radius, the 15 px dialog message). The detector now reports nothing on the
  static files or the running page.

### Verification

`scratchpad/pmtest/regress.js` §E (116 checks in all, green): the
never-loaded guard over every new write path (view create/toggle, Factory
touch and New, envelope insert/duplicate/move -- zero POSTs, zero beacons
with projects in memory), Hold/Publish for views and envelopes, payload shape,
one undo step each, presets == the generated block, previewGate == HitGate.
A scratch copy of the real data on port 8796 (`scratchpad/edhomeB`) was
driven in Chrome; `scratchpad/phaseBed/cdp/capture.mjs` (headless, CDP) shot
every mode at 1440 × 900, 1280 × 800 and 900 × 600 with no sideways overflow.

## Editor: Phases C and D (Directions, Monitor, Import, layout)

The editor side of the plugins' per-slice `directions` key (Wiper,
Outliner) and status files (every sequence-reading plugin), plus a sequence
import and the layout fixes the Phase B verification found. Three new files
in `static/` -- `directions.js`, `monitor.js`, `import.js` -- loaded before
`app.js` and checked in `missingDependency()`, like factory.js and
envelopes.js (they touch app.js's names only inside functions); one new
read-only endpoint in `server.py`.

### Directions mode (`directions.js`)

- **Stored in the plugins' own shape.** Each project carries
  `directions: [ { slice, wiper, outliner } ]` in `ChaserProjects.json`,
  holding only slices with at least one non-auto value, canonical spellings
  (`normaliseDirections()`: the parser's wider spellings such as `"Mirror V"`
  are read back as `mirror-v`; first entry per slice wins; all-auto dropped).
  `pluginPayload()` copies it into every derived file. Format and parser
  rules: `../Wiper/CLAUDE.md` → "Per slice: Auto, or the `directions` key".
- **The key is ABSENT when every slice is Auto**, not `[]`. A project that
  never set a direction writes byte-for-byte the file it wrote before, so an
  upgrade shows nothing pending in Hold and the plugins' "no key ->
  byte-identical" guarantee holds without depending on how they treat `[]`.
- **By slice name**, like `hiddenSlices`: Refresh never touches the list, a
  slice that disappears keeps its entry, names the wall does not have are
  ignored by the plugins. `activeViewObject()` returns null in this mode (as
  in Pixelmap): a direction is the same in every view, and hidden-in-All
  slices are dashed and unclickable because the plugins drop them.
- **Auto is drawn as the plugin derives it**, dashed and dimmer; set values
  solid. `wiperExtent()` is `wipe::SliceExtent()` line for line (winding
  normalised by swapping v1/v3 when the signed area is negative) and
  `wiperResolved()` is `ResolveBaseDirection()`; `outlinerResolved()` is
  OutlinerPlugin.cpp's rule (mean of the 4-vertex centres over All, ±1 px =
  mirrored). Verified: the editor's Auto equals the compiled C++ on all 91
  quads tried (every slice of every scratch project, plus synthetic rotated,
  reversed-winding and square ones) -- `scratchpad/phaseCD/parser/`.
  HalaTivoli's pillars really are rotated 90° in the XML: Auto on them runs
  *down the screen* along their own U, and an explicit "down" runs across.
  That looked like a bug on first sight and is exactly the plugin's frame.
- **Glyphs**: Wiper is a straight arrow along the slice's U or V (mirror: two
  arrows out of a centre bar); Outliner is a run around an inset copy of the
  quad from `v0` (the dot), clockwise on screen by the same signed-area test
  the shader uses. A slice whose inset is under 7 px gets no Outliner glyph at
  that zoom rather than a smear; the hover tag, the panel readout and the list
  still say it. Arrows are ink, never a signal colour: a direction is not lit,
  live, held or selected. Selection is cyan as everywhere.
- **Editing**: click cycles the target plugin's value (Wiper: auto → right →
  down → left → up → mirror-h → mirror-v; Outliner: auto → cw → ccw →
  mirrored). **Clicking a slice inside a selection of several moves the whole
  selection to the clicked slice's next value** -- cycling each would leave a
  box in as many states as it has slices. ⇧-click / box / list rows select;
  ⌃-click is left to the contextmenu handler (a Mac right-click). Right-click
  opens an in-page two-column menu (`openDirectionMenu`), acting on the
  selection when the slice is in it. Selection and the Wiper/Outliner toggle
  are navigation (localStorage for the toggle), never saved or undone.
- **One write path**: every edit is `setSliceDirections()` + one
  `scheduleSave()` -- one undo step however many slices, the never-loaded
  guard, Live/Hold.

### Monitor (`monitor.js`, `GET /api/status`)

- **Read-only end to end**: no write path, not in the document, not in undo.
  Polled every 500 ms only while `document.visibilityState` is visible
  (`visibilitychange` stops and restarts it); a server without the endpoint
  (404, an older process) is retried every 10 s and the count says *Off*.
- **Server** (`read_live_status()`): basename-only inside
  `Preferences/ChaserStatus/`, dotfiles skipped (the plugins write
  `.<name>.tmp` and rename), files over 64 KB, symlinks and malformed JSON
  skipped, only documented keys with their documented types passed on (each
  plugin writes a different subset). Under 5 s old = **live**; older with a
  live pid (`os.kill(pid, 0)`) = **idle** (in the composition, not rendered --
  a plugin only writes from ProcessOpenGL), listed dimmed with its age; older
  with a dead pid = left by a crashed Resolume and **deleted** -- only then,
  and only a file named exactly `<plugin>-<pid>-<instance>.json` with that pid
  inside. `ensure_status_dir()` creates `ChaserStatus/` at server start when
  Preferences exists, so the plugins' one-time mkdir never moves the
  Preferences mtime (which re-lists every Project dropdown) mid-show.
  `liveGeometry` is the file the live output really reads
  (`resolve_geometry_path`, cached on the pointer's mtime).
- **Mismatch** (amber *Check*, the "not yet / out of date" meaning *Source
  changed* already has): the instance's project resolved (`""` = Active =
  `publishedProject`, which in Hold may not be the open one); its
  `geometryFile` basename vs the project's `source` (or the live geometry for
  a live-sourced project); its `slices` vs the snapshot, accepted against the
  whole snapshot *or* All-minus-hidden because which one a plugin counts is
  its business. A plugin with no `project` field (Delayer) is never flagged.
- **Playhead**: instances on the open project's current sequence with no
  Pattern over it put an inner ring in the focus ink on that step's slices
  (`STAGE.playhead`, `drawMonitorPlayhead`) and a 3 px ink bar under that step
  cell. **No hue on purpose**: it is a position, not a state -- phosphor is
  lit, cyan selected, red/amber belong to the band. It differs from the edit
  step in shape (ring + bar under vs inverted cell + notch above). In Hold the
  instance plays the *published* steps, which may differ from what is drawn.
- Tested against hand-written status files in the scratch HOME
  (`scratchpad/phaseCD/feeder.py`: live Chaser/Outliner/Random/Sampler, an
  idle Wiper with a live pid, a dead-pid Bumper -- reaped -- a malformed Tiler
  file and a dotfile, both skipped).

### Import (`import.js`)

`⋯` → *Import from another project…* in the Sequences sidebar. `planImport()`
re-resolves each step with `resolveStepFromAnchors()` against this wall --
**bounds of the whole layout** (what the anchors were normalised against when
captured) but **candidates only from All minus hidden**: an import landing on a
big hidden backdrop slice would light nothing (found on HalaTivoli, whose
hidden *Left*/*Right* cover the wall). Remap deliberately still resolves over
every slice: on its own wall a step that lights a now-hidden slice is still
the user's choice. A sequence or step without usable anchors keeps the names
this wall has; a sequence that would place nothing is left out and reported.
The dialog shows, per sequence, *by position / by slice name, N not placed /
left out: reason*, and a preview canvas of this wall with the focused
sequence's slices numbered by their first step. Commit is one `scheduleSave()`
= one undo step; names go through the same uniquify rule (`Foo 2`); Factory
settings are dropped (their grid belonged to the other wall); every imported
sequence is re-anchored to this wall (`captureAnchors`). The plan is computed
again at commit, so an edit made while the dialog was open is respected.

### Layout fixes

- **The step strip has the transport row to itself.** The preview fields
  (BPM, rate, Echoes, Envelope, Sustain, Release) moved into a popover opening
  upward from a summary button (`#previewMenu`; IDs unchanged, so every
  binding still works) that shows the tempo and the envelope at a glance.
  Visible step cells, measured headless: 1440 × 900 17 (all 17 of the
  sequence; 18 fit), 1280 × 800 16, 1060 × 800 11, 900 × 600 9 -- were 8 / 6 /
  ~2.5 / 1.
- **Row actions overlay** the right end of a sequence / envelope row on hover
  (absolute, with a fade into the row's ground) instead of taking 104 px from
  the name in the flow; at ≤1180 px the count drops its "steps" word. Names
  are untruncated at rest at 1060 and 900 (measured with a long name plus the
  off-view stamp).
- **Factory**: core settings (Sequence, Start from, Direction, Block, Modulo)
  stay visible; Flip / Mirror / Ping-pong / Shuffle sit under **More**
  (`<details>`, open state per viewer in localStorage) whose summary counts
  how many are on, so closing it never hides an active setting. Flip / Mirror
  X|Y are `.toggle-btn`s with a tick box drawn in front of the axis; the old
  sunken `.seg` well read as two text fields and is gone from the CSS.
- **Overwrite is destructive.** `isDestructiveLabel()` (dialog.js) adds
  `Overwrite…` and `Export N, overwrite K` to Delete / Clear / Replace: danger
  outline, Cancel focused; the export dialog re-evaluates it when the version
  tick flips the label. And **Enter on a focused Cancel now answers Cancel
  explicitly** in the key handler: it used to rely on the button's own
  activation, and a synthetic Enter (the Chrome automation tool, possibly
  assistive tech) arrived without the keypress, so the dialog just stayed
  open. Checked in Chrome: Enter on the Overwrite dialog closes it, nothing
  written.

### Verification

- `scratchpad/pmtest/regress.js` §F (153 checks in all, green): the
  never-loaded guard over every new write path (direction set / cycle / reset,
  import commit and dialog -- zero POSTs, zero beacons), payload shape and the
  absent key, normalisation, one undo step each, selection cycling, Auto ==
  the C++ rules, Hold/Publish, directions surviving a Refresh that moves
  slices, import by position / name / left out / never onto a hidden slice,
  Monitor lines, mismatches and playhead, and that the Monitor never writes.
- A derived file written by the editor (`ChaserSequences - HalaTivoli.json`,
  8 entries) parsed by the real `Wiper/src/DirectionsParser.cpp`
  (`scratchpad/phaseCD/parser/rt.cpp`): every entry back exactly; Wiper's
  shared `SequenceFileParser` still parses the same file (10 sequences, 4
  hidden); a `č` name (Python's `ensure_ascii`) decodes to `Leva č`.
- Scratch HOME `scratchpad/edhomeCD`, server on 8794 only; real files' md5 +
  mtime identical before and after. Headless CDP captures
  (`scratchpad/phaseCD/cdp/capture.mjs`, `interact.mjs` with real mouse
  events) at 1440 × 900, 1280 × 800, 1060 × 800 and 900 × 600: no sideways
  overflow in any mode. Chrome (extension): real right-click menu, ⌘Z, and the
  Overwrite dialog. The impeccable detector reports nothing on the static
  files or the running page.

### Final verification notes (after Phases C/D)

Corrections and additions from the last independent Chrome pass (fixes are in
the code; `regress.js` is now 154 checks):

- **An instance the Monitor flags "Differs" draws no playhead.** Its step index
  belongs to a different wall (another geometry file or slice count), so a
  ring on this wall's slices would point at the wrong panels.
- **Import preview numbers every slice**, thin ones included (ink on a dark
  halo, drawn after all slices). An empty source sequence reads "empty,
  imported as it is", not "by slice name".
- **Undo/redo also returns you to the sequence and step where the edit
  happened** (`restoreUndoEntry`) — the current step itself is not an undoable
  edit. Known rough edge: undoing an import or a new sequence lands on the last
  sequence, because the entry records the position after the selection moved.
- **Directions:** the "N set" count is per plugin target (Wiper or Outliner),
  a list row is a selection toggle while a plain canvas click cycles the value
  (⇧ selects), and slice names are deliberately not drawn in this mode (hover
  tag only) — the "Names" setting has no effect here. `directions` is absent
  from the **derived** files when every slice is Auto; the project file keeps
  `directions: []`.

## Editor: Views page and the first click (2026-12-08)

A UX pass after the user found views and new sequences confusing ("ne ve
uporabnik takoj kam klikne"), modelled on Hybrid Constructs' Chaser app
(hybridconstructs.com/support/chaser: sequences, views, factory pages).

- **Views is a mode** (`views-mode`, `#viewsPanel`, `#modeViewsBtn` second on
  the rail). The old trap was that the same eye meant "hide from every plugin"
  in All and "member of this view" in a custom view, with the view picked in a
  dropdown above the list. Now the page has a view list (`#viewList`, All
  first, click selects, double-click renames) and the slice list under a title
  and a sentence (`#sliceSectionTitle`, `#viewMeaning`) that say which of the
  two the eye means. `#sliceSection` moved here; the Sequences sidebar holds
  only sequences.
- **On the Views page the wall shows membership**: the view's slices are drawn
  lit, the rest dashed; `hitTestSlice` includes hidden slices there
  (`visibleSlicesBigToSmall( slices, includeHidden )`) so a click can bring one
  back; a click is `setSliceHidden`, a box is always the group `hide` action
  (`boxActionFor`). Same write path as the eye, so undo, Hold and the
  never-loaded guard cover it (checked: click hides, `undo()` restores, the
  plugin file follows).
- **`#activeViewSelect` kept its ID** but moved into `#canvasTools` as a lens
  ("View: X"), hidden in Pixelmap, Directions and Views.
- **Working view vs the view being edited** (asked for: "two screens carry only
  a live feed and I don't want them in the editor"). `state.lensView` (the
  lens, Sequences/Factory) and `state.pageView` (selected on the Views page)
  are separate; `state.activeView` is whichever applies in the current mode
  (`applyViewForMode()`, called from `setMode`), so `isHidden()` and every
  caller keep working unchanged. The lens is remembered **per project in
  localStorage** (`chaserEditor.lensViews`, keyed by project name): it is a
  viewer convenience like zoom, so it is not in `ChaserProjects.json` and not
  in undo. With a custom lens, slices outside it are **not drawn at all**
  (the dashed hidden pass is skipped) and `computeTransform()` fits to the
  view's slices; on the Views page everything is still drawn and the fit
  stays on the whole wall so toggling never moves it. `setActiveView` sets
  `activeView` *before* `resetView()`, or the refit measures the old view.
  Rename / delete keep `lensView` in step.
- **Slice list grouped by Advanced Output screen** (`screenName`, already in
  every snapshot) when there is more than one: a `screen-row` with a group eye
  (any shown -> hide all, else show all, one undo step via `setNamesHidden`),
  members indented, grouped even when the XML interleaves screens.
- **New sequence asks nothing** (`newEmptySequence`): `Sequence N`, as many
  steps as the current sequence or 16. The plugins' Step covers one whole pass,
  so sequences of different lengths jump in tempo when switched (Hybrid's
  manual warns about the same). `⋯` adds *New empty*, *New from Factory…*,
  *Duplicate current* next to Import and Remap.
- **`#seqNav`** in the transport row names the current sequence in Sequences
  and Factory (`‹ ›`, `↑`/`↓`, double-click renames). The Factory's own
  `#factorySequenceSelect` is gone: it was a second place to pick the sequence.
- **`#stageHint`**: one line on top of the wall (`renderStageHint`, called
  from `render()`), `pointer-events: none`: no slices yet, no sequence, an
  empty view, an empty step, or what a click does on the Views page.
- **Pixelmap has its own view** (asked for: overlapping screens such as a
  live feed laid over the wall printed test cards on top of each other).
  `pixelmap.sliceView` in the project (absent = All), picked in the map bar
  (`#pixelmapViewSelect`), a document edit through `scheduleSave()` because it
  decides what the PNG holds. `activeViewObject()` returns that view in
  Pixelmap mode (it used to return null there), so `drawPixelmap`'s
  `isHidden()` filter, the lasso and the logo preload follow it with no change
  to the renderer. Read with `pixelmapViewName()`, never `pixelmapState()`,
  which would attach defaults to the document. With a view, file stems become
  `<project> - <view> - <Input|screen>` and Output skips screens with no slice
  in it; **without one every name and every pixel is what it was** (the code
  path is the old one). Rename and delete of a view keep `sliceView` in step.
- Screenshots for the README come from a synthetic "Demo wall" project in a
  scratch HOME (never the user's real project names, the repo is public),
  shot with headless Chrome over CDP at 1440 x 900, device scale 2. Layout
  checked at 900 x 600 in Sequences, Views and Factory: no sideways overflow.
