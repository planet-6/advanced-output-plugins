# Random — native FFGL plugin for Resolume Arena (macOS)

Sibling of `../Chaser/`, built from the same [Hybrid Constructs Chaser
suite](https://hybridconstructs.com/support/chaser/plugins/) documentation
("Random" section). Same "read Advanced Output XML from disk, one instance
covers the whole wall" architecture, but no Sequence/Pattern concept at
all — it periodically reshuffles a genuinely random subset of slices and
chases them. Read `../Chaser/CLAUDE.md` first for the shared foundation
(XML parsing, rotated-quad rendering, mtime-gated live reload) before this
file, which only covers what's different.

This folder is a **standalone CMake project**, sharing only the repo-root
FFGL SDK/tooling with the sibling plugins — never source code.
`ScreenSetupParser.{h,cpp}` and the shader pair are **deliberate verbatim
copies** of Chaser's (confirmed choice over a shared library, see
`../Bumper/CLAUDE.md` for the same reasoning). It also carries its own
verbatim copy of `SequenceFileParser` — not for sequences (it has none) but
for `hiddenSlices`, `views` and `envelopes` from the same file.

## What's different from Chaser

- **No Sequence/Pattern params at all.** Random generates its own step
  membership internally (a randomly-sized, randomly-chosen subset of the
  filtered slice list), so there's nothing to select a Sequence or Pattern
  for.
- **`Max Slices`** (slider 1–32, real units via `AddRangedParam`, capped at
  runtime to `max(1, min(round(maxSlices), totalSlots/2))`) controls how
  large the random subset can be; the actual count drawn each selection is
  uniformly random in `[1, maxAllowed]`. The half-of-available rule is the
  real product's documented one. Its other half — "a maximum of 7" — was a
  hard cap here too until Phase C, when the user asked for more: on a wall of
  a few hundred slices seven lit at once reads as almost nothing. The 7 is
  now simply gone (range 1–32), not a second cap; a small wall behaves
  exactly as before because the half rule bites first. Don't reinstate the 7
  "to match the docs".
- **`Speed`** denormalizes to a reshuffle interval in seconds (same
  higher-is-faster inversion as Bumper's Fade Speed/Blast Speed), and
  doubles as the Sustain/Release envelope's window length basis — "how fast
  slices fade out and the next random selection is made," per the docs. In
  Manual mode it is only the latter: each selection's fade length.
- **Genuinely random, not deterministic.** Chaser's own `Random` *Pattern*
  option is a pure hash of `(step, seed)` so every instance computes the
  same result independently (needed when there could be many instances).
  This plugin has no such constraint (one instance per wall) and the user
  explicitly wants real randomness ("I love random number generation"), so
  it uses an instance-local `std::mt19937` seeded from `std::random_device`
  — no seed param, no reproducibility, by design.
- **Envelope uses a `selectionHistory` deque** (most-recent-first) of
  `(chosen slice names, timestamp)` pairs instead of Bumper's
  `(stepIndex, timestamp)`. Each selection is gated by **its own** age
  (`HitGate`), and a slice takes the newest selection still in the fade
  window that chose it — so overlapping selections fade independently.
  `SelectionGates()` computes this by walking the history once and looking
  each chosen name up (name → slot map, duplicates chained), instead of the
  old walk-the-history-per-slice with a linear `std::find`: same answer
  (the scratch test compares the two over 400 random histories, bit for
  bit), but the old loop was 2.6 ms/frame at 1024 slices with a long Manual
  history.
- **The history is pruned by AGE, not by count.** Every frame, entries older
  than the current fade window (`hold + interval`) are dropped — they can
  never light anything again. It used to be capped at 40 entries, which was
  harmless while only the Speed timer added selections (at most ~10 fit in
  any window) and became a bug the moment Manual existed: hammering Next a
  few times a second would have cut selections that were still fading.
  `kHistoryCap` (4096) is now only a backstop. Corollary worth knowing:
  lowering Speed/Echoes and raising it again does not resurrect selections
  that fell out of the shorter window.
- **`View`** (index 1, after Project). `All` = every slice minus
  `hiddenSlices`; a custom view from the editor replaces that filter (hidden
  is *not* applied on top) and restricts both the shuffle and the hit test.
  **`Envelope`** (last, after Release) as in Chaser. Full reasoning, and why
  the Project setter reloads the file itself: `../Chaser/CLAUDE.md` →
  "Envelope and View".
- **An empty (or unmatched) custom view draws BLACK** since Phase C. It
  used to fall through to `SliceCount 0`, which is the shader's deliberate
  "nothing loaded" passthrough — so picking an empty view mid-show flashed
  the whole unmasked clip onto the wall. The plugin now uploads **one
  never-hit column** (a 1 px quad at (-10,-10), opacity 0) and sets
  `SliceCount 1`, so every pixel takes the ordinary "outside every slice"
  path. Same idea as Outliner/Tiler (theirs is an inside-out bounding box;
  `random.frag` has no box row), and **no shader change**, so no
  remove/re-add for this one. `All` with zero slices loaded keeps the
  passthrough — that is still the right failure mode for "no screen setup".
- **`All` with every slice hidden ("Hide all") draws BLACK too**
  (2026-12-13). The empty-view guard above only covered custom views, so
  `All` with every loaded slice in `hiddenSlices` still fell into the
  passthrough and showed the whole clip. `drawNothing` now covers both: the
  same never-hit column whenever the result is empty and either a custom view
  is selected or slices are loaded. Logged once per transition (`Random: all N
  loaded slices are hidden in the editor; nothing is drawn` / `slices visible
  again`); the status file carries `allHidden: 1` while it holds.
  Leaving the state logs `slices visible again` only when slices really became
  visible; switching to a custom view logs `view '<name>' selected (left All
  with every slice hidden); N slice(s) in it`, and a screen setup that dropped
  to 0 slices logs `no slices loaded any more (were all hidden); the clip
  passes through`.
- **Load problems are named in the log, not hidden in a count.** A readable
  screensetup file that is not valid XML logs `Random: screensetup PARSE FAILED:
  <file> -- 0 slices, ...`; an `AdvancedOutput.xml` whose `presetFile` points at a
  preset that is in neither `Presets/Advanced Output/` nor `Presets/screensetup/`
  logs `Random: preset '<name>' (presetFile in <file>) not found (or not valid XML) in <both paths>`
  (from `MissingPresetInfo`, the optional last argument of the parser copy). A
  sequence file that fails to parse logs `Random: sequence file PARSE FAILED: <file>`
  instead of the old `0 hidden slice(s), 0 view(s), ...` line, which a valid
  empty file also printed. The fallback behaviour itself is unchanged (0 slices = passthrough,
  broken sequence file = as if empty); only the log tells the cases apart.
  **Recovery, same as Chaser:** while a preset is missing, the plugin checks the
  tried paths' mtimes at most once a second (`missingPresetPaths`,
  `missingPresetMTimes`, `nextMissingPresetCheck`) and reparses as soon as one
  appears or changes, so saving the preset in Arena brings the slices back
  without touching `AdvancedOutput.xml`. Comparing mtimes, not mere existence,
  keeps a present-but-broken file from reparsing every second. The mtimes
  stored are the ones taken **before** the parse (the parser probes the same
  paths, so a snapshot taken after it would miss a preset created in between);
  when the paths were not known before (first parse, or a different preset
  name), `min()` is stored, so a file that exists by the next poll is reparsed
  once.
- **Panel (Phase C):** `Project 0, View 1, Scaling 2, Max Slices 3,
  Mode 4, Next 5, Speed 6, Echoes 7, Sustain 8, Release 9, Envelope 10`.
  Mode/Next went between Max Slices and Speed (the reference product's
  "Mode, Speed | Next" grouping), so Max Slices kept its index and Speed and
  everything after it moved up **two** — the user accepted this, same trade
  as Project and View. An older composition comes back two slots out of place
  from Speed on.
- **No `Sort Direction`.** A random subset has no ordering concept, so this
  param is dropped entirely rather than kept-but-unused.

## Mode and Next (Phase C)

- **`Mode`** (`FF_TYPE_OPTION`, `Auto | Manual`). **Auto** is the old
  behaviour: a new selection every Speed interval. **Manual** never picks on
  its own — the wall sits still (dark, once the last selection has faded)
  until `Next`.
- **`Next`** (`FF_TYPE_EVENT`, like Bumper's). In **Manual** each press is
  one new random selection, which then fades on its own with the Speed
  interval as its fade length plus Echoes/Sustain/Release/Envelope exactly as
  an Auto selection would. Rapid presses stack: every selection keeps its own
  fade (see the history notes above). In **Auto** a press forces a reshuffle
  *now* and restarts the Speed timer from the press — so mapping Next to a
  beat (MIDI, a BPM-synced trigger) lands selections on the beat, with the
  timer only filling gaps when the beat stops.
- **The setter only records the press time** (`pendingNextPresses`); the
  selection is picked in the next `ProcessOpenGL`, because picking needs the
  frame's filtered slice list. Each press keeps its own timestamp, so two
  presses inside one frame are two selections, and a fade starts at the
  press, not at the frame. Presses with nothing to pick from (empty view, no
  slices) are dropped, not saved up — otherwise a view switch could release
  a burst of stale presses. The release edge (host sends 0) is ignored.
- **Nothing is hidden in Manual.** Hiding the Speed-only controls was
  considered; there are none — Speed is the fade length in Manual, and Max
  Slices/Echoes/Sustain/Release/Envelope all still apply. If a Manual-only
  label were ever wanted ("Fade" instead of "Speed"), that is a rename, not a
  visibility toggle.

## 1024 slices (Phase C)

The `SliceData` texture is 1024 columns wide (was 256); slices past that are
dropped in file order and **logged once** (`Random: N visible slices, only the
first 1024 …`) — it used to cut silently. The per-frame CPU path was made to
scale with it: the view/hidden filter goes through a hash set, quad areas are
computed once per slice for the sort, and the gates come from
`SelectionGates()`. Measured at 1024 slices with a 360-entry Manual history:
2.6 → 0.3 ms/frame CPU. The GPU side is a different story and is shared by
every sibling — see `../Chaser/CLAUDE.md` → "1024 slices".

## Scaling: Mask / Fill / Stretch (Phase D)

`Scaling` (index 2) is visible and works, identically to Chaser's: `random.frag`
carries a verbatim copy of `ScaledSample()`/`InvBilinear`, and the plugin only
uploads `uniform int Scaling`. Mask is byte-identical to before (checked per
view); the default is **Mask**, not the reference product's Fill, because
saved compositions omit a parameter at its default and would otherwise switch
to Fill on load. Two Random-specific consequences, both deliberate: the
never-hit column of an empty view is never "hit", so it stays black under
Fill/Stretch too; and a custom view that leaves out a slice nested inside
another drops it from the hit test, so the outer slice owns that area and
shows its own picture there. Maths, traps and the verification table:
`../Chaser/CLAUDE.md` → "Scaling: Mask / Fill / Stretch (Phase D)". Shader
change → remove/re-add the effect.

## Shared-with-Chaser bug fixes applied here

- **Y flip in the fragment shader** (`shaders/*.frag`): `pixelPos` must be
  `vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx`. OpenGL's `uv` origin is
  bottom-left, Resolume's `InputRect` is top-left; without the flip every
  slice is mirrored about the composition's horizontal centre line. Invisible
  on a vertically symmetric test wall, which is why it survived so long. See
  `Chaser/CLAUDE.md` -> "Key implementation details" for the full write-up.

## Excluded on purpose (don't re-propose)

- **No `Screensetup Path` text param** — same reasoning as Chaser (see
  `../Chaser/CLAUDE.md` architecture history #4): the real product's panel
  has no such field, `ResolveScreensetupPath` always resolves the standard
  location.

- Everything already excluded for Chaser/Bumper (no live Slice-geometry
  API, no Blend Mode param) — see
  `../Chaser/CLAUDE.md`.
- **No shared library with Chaser/Bumper** — confirmed, full independence.
- **No seed/determinism param** — see "genuinely random" above; don't add
  one to make it match Chaser's Pattern=Random behavior, that's the wrong
  plugin for that use case.

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target Random
cmake --build build --target install_dev
```

Same shader-reload caveat as Chaser (remove/re-add the effect after a
shader edit); same live mtime-reload for the screensetup XML.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/Random-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Fields: project, view, mode (`Auto`/`Manual`), envelope, slices, geometryFile, plus `stepIndex` = **running count of selections made** (it moves on every reshuffle or Next; there is no sequence step) and `selected` = size of the newest selection still fading (0 = wall dark). `selectionsMade` exists only for this. `allHidden: 1` appears only while `All` is selected and every loaded slice is hidden (absent otherwise).

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic; locale-free numbers; never
throws) and the verification: `../Chaser/CLAUDE.md` → "Monitor status files".
`src/StatusWriter.h` is a byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; until then this bundle was built at `-O0`. See
`../Chaser/CLAUDE.md` → "Builds are Release by default".

## Communication norms

Same as `../Chaser/CLAUDE.md` — user writes in Slovenian, does all in-app
testing and reports back, prefer researching Resolume/FFGL specifics over
guessing.
