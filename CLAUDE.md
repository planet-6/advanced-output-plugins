# Resolume Arena FFGL plugins (macOS)

This repo hosts **thirteen independent FFGL plugins** for Resolume Arena —
nine effects and four blend modes — each in
its own top-level folder as a fully standalone CMake project (own
`project()` call, own `build/`, own `install_dev` target, own copy of any
shared-shaped source it needs). Building or editing one plugin cannot affect
another — that independence is intentional, not an oversight, confirmed
explicitly by the user more than once; see each plugin's own `CLAUDE.md` for
why.

## What is in git, and what is only on this disk (since 2026-12-02)

The repository is **`planet-6/advanced-output-plugins`** on GitHub (public;
moved from the private `kuncgregor/resolume_plugin`). It tracks only the
**eleven slice plugins and the Sequence Editor** — the things that read
Advanced Output — plus the shared tooling. Two plugins described below are
not in it, at the user's request:

- **`MaskBlend/`** stays in this folder but is **local only**: listed in
  `.gitignore`, never committed. It still builds exactly as before through
  the repo-root `vendor/ffgl`, `cmake/` and `scripts/`.
- **ColorGrade** moved out to **`~/Documents/Resolume_colorgrade`**, its own public
  repository `planet-6/colorgrade`, with its own copies of the FFGL SDK
  submodule, `cmake/Info.plist.in` and `scripts/install_dev.sh`. Its
  `CLAUDE.md` moved with it; references to `ColorGrade/…` in this file and in
  code comments now mean that repo.

**SliceEdge was removed on 2026-12-13** as legacy and unmaintained, at the
user's request. It was local only (untracked since 2026-12-02); its folder and
the `SliceEdge.bundle` symlink from `Extra Effects` went to `~/.Trash`, and its
older history is still in the git log (`git log -- SliceEdge`). Its good
effects live on in `Outliner/`. Mentions of SliceEdge in code comments
("ported from SliceEdge") are history, not a dependency. Its FFGL ID `SLED` is
retired: don't reuse it, old compositions may still reference it.

The old commit messages were rewritten on 2026-12-02 to drop the
`Co-Authored-By: Claude` / `Claude-Session:` trailers before the repo went
public (trees, authors and dates unchanged); a bundle of the pre-rewrite refs
is in `~/Documents/resolume_plugin-backup-2026-12-02/`.

Plans for new plugins (P6 Phaser, P6 Light Blend, P6 Loop, the Planet 6 Light
and P6 Overlay packs) and the rules shared with the other Planet 6 apps
(Resolume Timeline, P6 Studio, P6 Desk) live outside this repo in
`~/Documents/Planet 6 Resolume Apps/plans/` — start with `README.md` there; new plugins are
specified in `PLUGINS.md`, shared vocabulary and parameter ownership in
`P6-CONTRACT.md`.

- **`Chaser/`** — reads Resolume's Advanced Output slices from disk, one
  instance gates a whole wall's opacity per slice, per a step sequence you
  either build with Pattern presets or author visually in the companion
  `Chaser/SequenceEditor/` web app. Step is externally driven (Resolume's
  own BPM Sync/Timeline/FFT), no internal clock. See `Chaser/CLAUDE.md`.
- **`Bumper/`** — sibling of Chaser, same foundation, but a hands-on
  percussive transport (Next/Previous/Blast/Auto Reset) instead of an
  animatable Step. See `Bumper/CLAUDE.md`.
- **`Random/`** — sibling of Chaser, same foundation, but periodically
  reshuffles a genuinely random subset of slices instead of using a
  Sequence/Pattern. See `Random/CLAUDE.md`.
- **`Outliner/`** — sibling of Chaser, same foundation, but strokes an
  outline *inside* each slice (with optional tapered lines running around
  each perimeter) instead of gating the slice's full opacity. The sequence
  gates the outline; Phase/Length/Count animate the line on top of it. Also
  carries the good effects of the removed `SliceEdge` (Rotating Rays, Side To
  Side, Up & Down, Chaser wave, Rainbow, Glow, 2nd Edge, Inner Color). See
  `Outliner/CLAUDE.md`.
- **`Tiler/`** — sibling of Chaser, same foundation, but fills each slice
  with a grid of animated pixel tiles (squares or circles; Rainbow / Minimal
  / Texture coloring, or the clip sampled directly; optional grid lines)
  instead of gating the slice's full opacity. The sequence gates which slices
  tile at all; Phase/Length/Seed/Randomise/Fan Comp animate and scatter the
  tiles on top of that. It was the first plugin here to need a real 2D
  coordinate **local to a slice**, so the original inverse-bilinear solve
  (`InvBilinear` in `shaders/tiler.frag`) lives here; it has since been copied
  verbatim into Sampler, Wiper and the Chaser/Bumper/Random Fill/Stretch path.
  See `Tiler/CLAUDE.md`.
- **`Sampler/`** — sibling of Chaser: fills every slice of a View with one
  colour sampled from the input under it (Center / Average / Blend). No
  sequence. ID `P6SM`. See `Sampler/CLAUDE.md`.
- **`Wiper/`** — sibling of Chaser: on each step a gradient band sweeps across
  that step's slices along each slice's own axes, Auto (Step-driven) or Manual
  (Next), with per-slice directions from the editor. ID `P6WP`. Carries a unit
  test suite (`tools/run_tests.sh`). See `Wiper/CLAUDE.md`.
- **`Delayer/`** — sibling of Chaser: the step index becomes a time offset into
  a GPU frame history (Frames / Seconds / Beats). ID `P6DL`. Carries a unit
  test suite (`tools/run_tests.sh`). See `Delayer/CLAUDE.md`.
- **`ChaserBlend/`, `BumperBlend/`, `RandomBlend/`** — Chaser, Bumper and
  Random as **blend modes** (`FF_MIXER`, two inputs): the same gate, used to
  mix the wet input over the dry one per slice. IDs `P6CB`, `P6BB`, `P6RB`.
  `ChaserBlend/CLAUDE.md` has the research on how Arena treats a mixer; the
  other two point at it.
- **`MaskBlend/`** — a blend mode that uses the wet input's luminance as a mask
  on the dry one (`Invert` optional). Reads nothing off disk. ID `P6MK`. See
  `MaskBlend/CLAUDE.md`.
- **`ColorGrade/`** — the odd one out: **not** a sibling of Chaser and, like
  MaskBlend, reads nothing off disk except its own shaders. Lumetri's
  Basic Correction as one live effect — saturation, vibrance,
  exposure/contrast/highlights/shadows/whites/blacks, gamma, R/G/B gain, mix,
  dither, bypass. Deliberately **no** white balance: Temperature/Tint and the
  CAT02 adaptation behind them were built and then removed at the user's
  request (restore `src/WhiteBalance.{h,cpp}` from git history, don't rewrite). It knows nothing about
  slices, so it works on a clip, a layer, a group or the whole composition with
  no code for it, and it exists to move colour correction off the LED processor
  and into the show. Its parameters deliberately mirror Lumetri's panel —
  same names, same order, same ranges, neutral at the centre of every
  slider's travel — because a Resolume parameter is dragged, not typed, so a
  wider range only buys a coarser mouse. Widening one back is a regression;
  see `ColorGrade/CLAUDE.md` → "Why the ranges are narrow". Carries an
  offscreen test suite (`tools/run_tests.sh`) — no longer the repo's only one:
  `Wiper/tools/` and `Delayer/tools/` have their own. See `ColorGrade/CLAUDE.md`.

Every slice-reading plugin carries its **own copies** of the shared-shaped
code, copied verbatim from `Chaser/` rather than shared via a library — a bug
fix to that logic needs to be applied to each copy that needs it, by design
(see `Bumper/CLAUDE.md` / `Random/CLAUDE.md` for why a shared "ChaserCore"
library was considered and rejected). Current copies, checked with `md5`:

| File | Copies | Where |
|---|---|---|
| `SequenceFileParser.{h,cpp}` | 11, **byte-identical** | Chaser, Bumper, Random, Outliner, Tiler, Sampler, Wiper, Delayer, the three slice blends |
| `ScreenSetupParser.cpp` | 11, byte-identical | same eleven |
| `ScreenSetupParser.h` | 11; 9 identical, Bumper's and Random's differ only in two comment lines naming their own plugin | same eleven |
| `StatusWriter.h` | 11, byte-identical, header-only | same eleven (MaskBlend writes no status) |
| `DirectionsParser.{h,cpp}` | 2, byte-identical | Wiper, Outliner |
| `SliceGrid.h` | 11, byte-identical, header-only | same eleven; plus the identical `SliceGridCells`/`SliceGridSpan`/`SliceGridAt` block in each of their `.frag` files |
| `InvBilinear()` (GLSL) | 6 | `tiler.frag` (original), `sampler.frag`, `wiper.frag`, `chaser.frag`, `bumper.frag`, `random.frag` |

So a fix to the ScreenSetup or sequence parsing now goes into **eleven**
folders. Diff against Chaser's copy before and after; a copy that has drifted
is a bug waiting for the next fix to miss it. `Outliner/` and `Tiler/`
additionally carry `ColorParam.h` and `SharedClock.{h,cpp}`, originally copied
out of the now removed `SliceEdge/`; those two copies are the only ones left.

**Display names are "Planet 6 …"** (Chaser, Bumper, Random, Outline, Tiler,
Sampler, Wiper, Delayer — the user's choice, to keep them apart from Hybrid
Constructs' commercial plugins of the same names); the blends are "P6 Chaser
Blend", "P6 Bumper Blend", "P6 Random Blend" and "P6 Mask Blend", because
"Planet 6 Chaser Blend" does not fit. FFGL's `PluginInfoStruct::PluginName` is a
hard 16-char field, which is why Outliner shows as "Planet 6 Outline" (and
"Planet 6 Sampler" / "Planet 6 Delayer" are exactly 16); check the length of
any new name. Renaming is safe: `.avc` compositions reference a plugin by
`uniqueTypeId` (the 4-char ID), never by name — so **never change an ID**, that
is what would orphan every saved instance. IDs: `SLED`, `CHSR`, `BUMP`, `RAND`,
`OTLN`, `TILR`, `CGRD` (the originals, unchanged; `SLED` was SliceEdge's,
retired with it) and `P6SM`, `P6WP`, `P6DL`,
`P6CB`, `P6BB`, `P6RB`, `P6MK` (new; the `P6` prefix keeps clear of any ID the
commercial product uses). Folder, bundle and class names stay as they are.

**SliceEdge vs Outliner (history)** — the removed SliceEdge *discovered* the
slice shape by ray-marching a clip's alpha channel (one instance per slice);
Outliner *reads* the real `InputRect` corners out of the XML (one instance per
wall). Knowing the corners is why Outliner's stroke and perimeter walk are
exact closed-form arithmetic instead of a march plus an approximation. The
"Chaser" in Outliner's effect list is SliceEdge's perimeter light-wave effect,
unrelated to the standalone `Chaser` plugin.

## What's actually shared between them

Only things that are **tooling/SDK, not plugin code**:

- `vendor/ffgl/` — Resolume's official FFGL 2.x C++ SDK (git submodule).
- `cmake/Info.plist.in` — generic macOS bundle Info.plist template.
- `scripts/install_dev.sh` — generic script (takes a bundle path as `$1`)
  that symlinks a built `.bundle` into
  `~/Documents/Resolume/Extra Effects/`.

Each plugin reaches these via a relative `${CMAKE_SOURCE_DIR}/..` path from
inside its own `CMakeLists.txt` (see `REPO_ROOT` in each). Nothing else is
shared — no shared `src/`, no unifying top-level CMakeLists.txt.

**tinyxml2 is not shared either**, and the eleven XML-reading plugins don't
even agree on how to vendor it: `Chaser/`, `Bumper/` and `Random/` each carry
their own `vendor/tinyxml2` **git submodule** (three separate `.gitmodules`
entries, all pinned to the same commit), while `Outliner/`, `Tiler/`,
`Sampler/`, `Wiper/`, `Delayer/`, `ChaserBlend/`, `BumperBlend/` and
`RandomBlend/` carry `vendor/tinyxml2/tinyxml2.{h,cpp}` as **two plain files**
committed directly, with no `.gitmodules` entry at all (the `.cpp` is
byte-identical to the submodules' checkout). `ColorGrade/` and
`MaskBlend/` read no XML and have no `vendor/`. Both ways work; the difference
is only that the plain-file folders were built later and the copied pair is
the same independence principle taken one step further. Don't "tidy" them into
agreement — that is the shared library that was already rejected, wearing a
different hat.

A clone therefore needs `--recurse-submodules` (or
`git submodule update --init --recursive`). Without it, CMake cannot
configure *any* plugin, because `vendor/ffgl` is empty.

## Build all

```sh
cmake -S Chaser -B Chaser/build
cmake --build Chaser/build --target install_dev

cmake -S Bumper -B Bumper/build
cmake --build Bumper/build --target install_dev

cmake -S Random -B Random/build
cmake --build Random/build --target install_dev

cmake -S Outliner -B Outliner/build
cmake --build Outliner/build --target install_dev

cmake -S Tiler -B Tiler/build
cmake --build Tiler/build --target install_dev

# ColorGrade lives in ~/Documents/Resolume_colorgrade (planet-6/colorgrade):
#   cmake -S ~/Documents/Resolume_colorgrade -B ~/Documents/Resolume_colorgrade/build
#   cmake --build ~/Documents/Resolume_colorgrade/build --target install_dev

cmake -S Sampler -B Sampler/build
cmake --build Sampler/build --target install_dev

cmake -S Wiper -B Wiper/build
cmake --build Wiper/build --target install_dev

cmake -S Delayer -B Delayer/build
cmake --build Delayer/build --target install_dev

cmake -S ChaserBlend -B ChaserBlend/build
cmake --build ChaserBlend/build --target install_dev

cmake -S BumperBlend -B BumperBlend/build
cmake --build BumperBlend/build --target install_dev

cmake -S RandomBlend -B RandomBlend/build
cmake --build RandomBlend/build --target install_dev

cmake -S MaskBlend -B MaskBlend/build
cmake --build MaskBlend/build --target install_dev
```

Tests: `Wiper/tools/run_tests.sh`, `Delayer/tools/run_tests.sh`, and
`~/Documents/Resolume_colorgrade/tools/run_tests.sh` for ColorGrade.

### Speed: the slice candidate grid and the offscreen bench (2026-12-13)

Every slice shader finds a pixel's slice with a first-match loop. Until
2026-12-13 that loop ran over **every** slice for **every** pixel, so the cost
was pixels x slices: on a 4K output with 200 slices the eleven plugins took
8.3 to 17.4 ms per frame in wall time (Chaser on a 7680x2160 wall with 400
slices: 65 ms).
`src/SliceGrid.h` (one byte-identical copy per slice plugin) now splits the
canvas into power-of-two cells, only when the geometry or the canvas size
changes, and stores for each cell the ascending list of SliceData columns that
can hit a pixel there. The shader walks only that list with the same test on
the same data in the same order, so the first hit, and therefore every output
pixel, is identical; at 4K it is 0.74 to 1.35 ms in wall time (1080p 0.23 to
0.42 ms; wide wall 1.4 ms). Why no slice can be left out
(bounding-box shaders vs. point-in-quad-only shaders, why degenerate quads go
into every cell) is written at the top of `SliceGrid.h`. Rules that follow:

- `Update()` must get exactly the columns uploaded to SliceData and the same
  count the shader gets as `SliceCount` (also the one never-hit column of
  hide-all, and 0 when nothing is loaded), or a cell list can point at stale
  columns.
- Outliner, Tiler and Sampler use `Reject::BoundingBox` (their loop rejects by
  the bounds row first); the others `Reject::QuadOnly`. A plugin that adds or
  drops that bounds check must switch mode with it.
- Texture units 14 and 15 belong to the grid in every slice plugin.

`tools/bench_slices/` is the offscreen bench for all of them: `bench.sh
<Plugin>` links the plugin's sources into a CGL context, writes a synthetic
~200-slice wall (not vertically symmetric) into a fake `HOME`, freezes
`steady_clock` at 1/60 s per frame and prints wall ms per frame, CPU ms and
memory at 1080p and 4K. **The time is wall time, not a GPU timer query
(2026-12-13):** frames are rendered back to back into two alternating host
FBOs, `glFinish` only after each block of 12 frames, and wall ms per frame is
the median over 40 blocks (`--blocks N`; p10/p90 across blocks are printed as
the spread). There is no `GL_TIME_ELAPSED` query in the measured loop: on this
M3 Pro (Apple's GL runs on Metal) a query around a frame splits the GPU work
and mis-measures it (see the rejected host clear below: the query showed a
win while wall time got worse), and a `glFinish` after every frame times an
idle-GPU start that no host has. `--gpuquery` still prints the old isolated
query number as a clearly labelled, unreliable extra. CPU ms is only the
`ProcessOpenGL` call itself, median over all measured frames. The bench's own
clock is `clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)`, because `steady_clock`
is the fake one. `diff_vs.sh <Plugin> <other repo copy>` compares the output
pixel for pixel (RGBA8 and RGBA32F, nine parameter scenarios, edge-case and
hide-all walls, and the normal wall again under seven host GL states via
`--host`: blend on, offset or smaller viewport, partial or full scissor,
colour mask without alpha, pre-filled target; the bench also fails if
`ProcessOpenGL` leaves the host's clear colour, viewport, blend, scissor, mask
or texture bindings changed). Run it against a `git archive HEAD` export after
any change to a shader or to the upload code (`git archive` leaves out the
tinyxml2 submodules: symlink `*/vendor/tinyxml2` from the repo into the export).

**Rejected: clearing the host FBO before the output draw (2026-12-13).** The
tile-GPU idea (a full-attachment `glClear`, guarded to be lossless, so the
driver skips loading the old target) was implemented in all plugins and
measured with the clear toggled per frame inside one bench process (Chaser,
Wiper, MaskBlend; RGBA8 and RGBA32F). Without a `GL_TIME_ELAPSED` query,
wall time at 1080p and 4K did not move (under 0.01 ms). With the query, GPU
ms dropped ~0.14 ms at 4K while wall time rose ~0.22 ms, so the bench's GPU
column alone can show a win that is not one. Separate `bench.sh` processes
also drift between two machine states (CPU ~0.04 or ~0.08 ms per frame), so
small A/B differences need alternation inside one process. Output was
bit-identical; it was dropped for zero gain.

### Builds are Release by default — except ColorGrade

Until Phase D5 every plugin built at **-O0**: no `CMakeLists.txt` set
`CMAKE_BUILD_TYPE`, and an empty build type on a single-config generator means
no `-O` flag at all. Twelve of the thirteen `CMakeLists.txt` now default it to
`Release` (`-O3 -DNDEBUG`) when nothing was asked for; `-DCMAKE_BUILD_TYPE=Debug`
still wins. **`ColorGrade/` was not given the default** (nor was the since
removed SliceEdge) and its `build/CMakeCache.txt` still has an empty build
type, so it still builds at -O0 unless told otherwise. Any CPU timing in an older note was measured on
an -O0 bundle. Details: `Chaser/CLAUDE.md` → "Builds are Release by default".

### Release builds read shaders from the bundle (2026-12-13)

A dev build bakes `<PLUGIN>_SHADER_DIR` (the absolute `shaders/` path of this
checkout) into the binary, which is fine for the edit-and-re-add loop and
useless on any other Mac. `-DP6_SHADERS_IN_BUNDLE=ON` (off by default) copies
`shaders/*.vert|frag` into `Contents/Resources` and makes `ShaderDir()` in each
`<Plugin>Plugin.cpp` find that folder with `dladdr` on its own address; a
shader that cannot be opened is logged as "shader file NOT readable: <path>".
`P6_BUNDLE_VERSION` (cache, default `1.0.0`) is the Info.plist version.
`scripts/make_release.sh vX.Y.Z` builds all eleven that way in
`<Plugin>/build-release` (universal, macOS 11, ad-hoc signed), fails if any
`/Users/` path is left in a binary, runs the Wiper/Delayer suites, a short
`bench_slices` per plugin and `tools/bundle_smoke` (loads the finished bundles
through `plugMain` like Arena, native and Rosetta), and writes the zip,
`SHA256SUMS` and `RELEASE_NOTES.md` to `dist/vX.Y.Z/` (git-ignored). The zip's
user files (`Install.command`, `INSTALL.txt`, `USER_GUIDE.txt`, release notes
per version) live in `release/`. Users install into
`~/Documents/Resolume Arena/Extra Effects`, the folder a fresh Arena scans;
`install_dev.sh` keeps using `~/Documents/Resolume/Extra Effects`, which Arena
only scans because it was added in its preferences on this Mac.

## `README.md` vs the `CLAUDE.md` files

There are now two kinds of documentation here and they are **not**
interchangeable:

- **`README.md`** (repo root) is for a person arriving cold: what the
  plugins are, requirements, how to build, what each parameter does, how to
  install and drive the Sequence Editor. It states *what is true*, not how it
  was arrived at.
- **`CLAUDE.md`** (root and one per plugin) is the reasoning: why a decision
  went the way it did, which plausible alternative was rejected and on what
  evidence, and above all the traps — the failures that look like something
  else. None of that belongs in the README.

The overlap is deliberate but small. Three things are repeated into the
README because a user hits them early and cannot deduce them: the Advanced
Output `presetFile` pointer, that disk-loaded shaders reload only at instance
load, and that the panel size (inspector: *Panel width / height px*, keys
`sizeX`/`sizeY`) is one panel in pixels rather than a count.

**Keep the README honest when the code changes.** It contains facts pulled
out of the source — parameter lists from each plugin's `PT_` constants, paths
from `server.py`, the rescan wording from `install_dev.sh`'s own output, the
port from `chaser-editor`. Adding or renaming a parameter, moving a path, or
changing a default makes it wrong, and unlike a `CLAUDE.md` note nobody will
notice. Check it against the source rather than from memory — that is how it
was written.

## Advanced Output XML: follow `presetFile`

`Preferences/AdvancedOutput.xml` collapses to a ~220-byte pointer
(`<ScreenSetup presetFile="…">`, no `<screens>`) the moment a *named* screen
setup is loaded in Arena; the geometry moves to
`Presets/Advanced Output/<name>.xml`, which additionally wraps it in an
`<XmlState>` envelope. A parser that doesn't follow the pointer sees zero
slices and the plugin looks broken. All eleven copies of
`ScreenSetupParser.{h,cpp}` handle this and report the file the geometry really came from so reloads can mtime-gate on
it. Full
detail in `Chaser/CLAUDE.md` → "AdvancedOutput.xml is not always the
geometry".

**Fallbacks are loud (2026-12-13).** Each fallback below keeps its documented
behaviour (0 slices -> passthrough, no sequences -> All Slices, and so on) but
now leaves its own log line, so it can't pass for a valid empty result:

- a `presetFile` pointer whose preset is in neither folder (or is not valid
  XML): `ParseScreenSetupXml` still returns true with no slices, and fills the
  optional `MissingPresetInfo` (preset name + the paths tried). The plugin logs
  `<Plugin>: preset '<name>' (presetFile in …) not found (or not valid XML)
  in <paths> -- 0 slices, …` and, while it is missing, checks those paths at
  most once a second, so the wall comes back on its own when the preset
  appears. The mtimes it compares against are taken **before** the parse
  (`min()` for paths not known yet), so a preset created between the parser's
  probe and the snapshot is still noticed on the next check;
- an unparseable screen setup: `<Plugin>: screensetup PARSE FAILED: <path>`;
- an unparseable `ChaserSequences.json`: `<Plugin>: sequence file PARSE
  FAILED: <path>` instead of `loaded 0 sequence(s)` (Wiper also logs
  `directions PARSE FAILED`, Outliner `slice directions PARSE FAILED`, each
  once);
- every slice plugin and slice blend logs the vert/frag byte counts in
  `InitGL` before compiling, then `InitGL FAILED -- …` on either failure path
  (MaskBlend, which reads no slices, is not part of this).

## Composition coordinates are top-left, OpenGL's `uv` is bottom-left

The point-in-quad fragment shader (`Chaser/shaders/chaser.frag` and its
copies in every slice-reading plugin — Bumper, Random, Outliner, Tiler,
Sampler, Wiper, Delayer and the three slice blends) must build its test point
as

```glsl
vec2 pixelPos = vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx;
```

`InputRect` in the Advanced Output XML is measured from the **top** left of
the composition; OpenGL's `uv` origin is the **bottom** left. Dropping the
flip mirrors every slice about the composition's horizontal centre line.

This shipped broken for a long time because it is **invisible on a
vertically symmetric wall**: the mirrored slice lands where another slice
already is, the mask still lines up, and only the *order* of the chase looks
wrong. That is precisely why it presented to the user as *"the plugin is
still playing the old slice positions"* and cost a full round of work aimed
at the sequence data. Full write-up in `Chaser/CLAUDE.md` → "Key
implementation details".

**Debugging rule that follows from it:** when slice positions look wrong,
first compare the plugin's own per-slice log lines (`Chaser:   slice[i] ...
quad(...)`, printed on every reparse) against Arena, and check for a Y mirror
(`1080 - y`), *before* suspecting sequences, staleness or the parser.

**Cheaper still, and it needs nobody:** render the real shader offscreen and
measure it yourself. An offscreen `CGLCreateContext` + FBO, the same
`SliceData` texture upload the plugin does, `glReadPixels` to raw RGBA, and a
~15-line stdlib-only Python PNG writer settles a geometry question in one
pass with no Resolume and no GUI. This is how `Outliner/` and `Tiler/` were
both verified before the user ever loaded them — see `Outliner/CLAUDE.md` →
"Verifying without Resolume", and `Tiler/CLAUDE.md` → the same heading, which
adds the `glslcheck` link probe and a table of the specific numeric checks.

**The synthetic wall used for this must not be vertically symmetric**, or the
one bug it exists to catch is the one bug it cannot see. `Tiler/`'s harness
uses a 9×5 grid with the top row removed for exactly that reason.

**The hit test is first-match-wins, so the upload order decides overlaps.**
Every copy of the shader breaks out of its slice loop on the first quad that
contains the pixel. With slices nested inside each other (three concentric
squares is the user's real case) whichever sat first in the Advanced Output XML
won every overlapping pixel, and the inner slices could never be lit. Every
slice plugin now uploads slices **smallest quad area first** (`QuadArea`,
shoelace on the real quad, never the bbox), so a nested slice wins inside
itself and the bigger one still owns the ring around it. Chaser, Bumper,
Random, Sampler, Wiper, Delayer and the blends simply sort the visible list. Outliner and Tiler must **not** do that: their per-slice
randomness, Odd/Even and mirror pairing are keyed on the slice's file-order
index, so sorting the list would change how every saved composition looks. They
compute everything in file order and only permute the texture columns. The
Sequence Editor draws and hit-tests in the same order (biggest first, smallest
on top), so what you click is what the plugins light.

**No sequence means every slice is lit.** Chaser, Bumper, Wiper, Delayer and
the Chaser/Bumper blends show `All Slices` when a project has no authored
sequences and treat it as one step holding every slice (gate 1 in Chaser;
every slice wipes in Wiper; nothing is delayed in Delayer), the same meaning
as Outliner's and Tiler's permanent first entry. Adding the effect therefore
masks the clip to the wall instead of blacking it out.

**Hiding every slice is not "nothing loaded" (fixed in all eleven slice
plugins and blends, 2026-12-13).** With slices loaded but every one hidden in
the editor (on `All`; a custom view already had this guard), the visible list
is empty, and `SliceCount 0` would trigger the shader's deliberate "nothing
loaded" passthrough (the whole clip, or all-wet in a blend). Each plugin now
uploads one never-hit column (a 1 px quad off the canvas, or an inside-out
bounding box in Tiler/Sampler/Outliner) with `SliceCount 1`, so every pixel takes the
ordinary "outside every slice" path: exactly what one hidden slice already
does in that plugin (black or Show Original in Chaser, Bumper, Random,
Outliner, Tiler, Sampler, Wiper; nothing shown in Delayer; dry in the blends).
The transition is logged once (`<Plugin>: all N loaded slices are hidden …`)
and the status file carries `allHidden: 1`. "Nothing loaded" keeps the
passthrough.

## `SetParamRange` means the parameter speaks REAL units, not normalised

A parameter registered with `SetParamRange( i, lo, hi )` exchanges **real
values** with the host in both directions: Resolume displays the declared
default, sends that same number to `SetFloatParameter`, and expects
`GetFloatParameter` to hand it back. It does **not** send normalised 0–1 and
merely print a prettier number — that belief was written down here as fact for
a long time and it is false.

The SDK settles it without any experiment.
`ffglqs::Plugin::AddParam( shared_ptr<ParamRange> )` in
`vendor/ffgl/source/lib/ffglquickstart/FFGLPlugin.cpp` passes
`param->GetValue()` — the real value — into `SetParamInfo`, then writes
`defaultFloatVal` directly to get past `SetParamInfo`'s own 0–1 clamp, and
`ParamRange` carries a separate `GetNormalizedValue()` for shader use precisely
because the stored value is not normalised.

**Why this hid for so long, in every plugin here:** a `Normalize` /
`Denormalize` pair cancels itself. As long as the host echoes each declared
default back unchanged, `Denormalize( Normalize( x ) ) == x` and nothing looks
wrong at the defaults — which is where most testing happens. It only breaks
where the round trip cannot survive: ColorGrade declared R Gain's default as
`0.5` against a declared range of `50..150`, Resolume clamped it to `50`, sent
`50` back, and `Denormalize( 50, 0.5, 1.5 )` produced a channel gain of
**50.5×**. Adding the effect and touching nothing blew the frame to white.

`ColorGrade/src/ColorGradePlugin.cpp` → `AddRangedParam` is the corrected
pattern, and `ColorGrade/tools/test_params.cpp` is the test that catches it.

**The five original sibling plugins had the same bug, and it was visible after
all** (fixed in all five, each with its own copy of `AddRangedParam`; every
plugin built since — Sampler, Wiper, Delayer and the blends — used
`AddRangedParam` from the start). **SliceEdge was the one exception** and was
removed on 2026-12-13 with the bug unfixed (its Edge Width, Offset, Effect
Cycles and Speed paired `SetParamInfo( …, Normalize( … ) )` with
`SetParamRange`). The belief that
they were "not visibly broken because their defaults round-trip" only held for
untouched sliders with a minimum of 0. The user's own saved compositions settled
it without any experiment: Outliner stored `Echoes` as `1.18` (a normalised
value never exceeds 1), so every dragged Echoes had been 8× too long (32× under
the old 0–32 range); Tiler stored `Tile Size` as `value="2"` against a
`default="0.622"` (= `Normalize( 80, 1, 128 )`), which the plugin turned into
~255 px tiles; and an Outliner's `Count` / `Effect Cycles` came back as `1`,
which `Denormalize( 1, 1, 8 )` made 8 lines and 16 cycles on every fresh
instance. **Grep the `.avc` files under `~/Documents/Resolume Arena/Compositions`
for `<ParamRange name="…"` before reasoning about what the host sends** — it is
the cheapest ground truth there is.

The fix changed what saved values mean, deliberately: a saved instance now
behaves the way its own slider reads. Instances whose look depended on the
overdrive (a Tiler at "Tile Size 2", an Outliner left at Count/Effect Cycles
"1") look different after the rebuild and need those sliders set once.

The integer parameters that had `SetParamRange` (Tiler `Tile Size`, Outliner
`Count` / `Effect Cycles`, Random `Max Slices`, and since then Wiper `Loops`)
are `FF_TYPE_STANDARD` sliders, for the same reason `Echoes` did (next section): an
integer is drawn as an un-draggable `-`/`+` stepper. Each stores the raw float
so the host's slider never snaps, and rounds where the value is consumed.

## `Echoes` is a slider (`FF_TYPE_STANDARD`), not an integer, in all eight

(Eight of thirteen: ColorGrade, Sampler, Wiper, Delayer and MaskBlend have
no `Echoes` parameter.)

Every plugin that has an `Echoes` param — Chaser, Bumper, Random, Outliner,
Tiler, ChaserBlend, BumperBlend, RandomBlend — registers it as **`FF_TYPE_STANDARD`** with range **0–8**, holds it as
a **float**, and takes it in real units (see above) without rounding. It is deliberately *not*
`FF_TYPE_INTEGER`: Resolume draws an integer param as a `-`/`+` stepper with no
draggable slider, and the user could not set it at all that way ("echos ni na
sliderju … da ni samo tako 0 1"). Standard makes it a real slider like
Sustain/Release, and keeping it fractional (a 2.5-step hold is legal) means the
whole travel does something.

Two hold families consume that float, both fine with fractional values:

- **Step-based** (Chaser/Outliner/Tiler/ChaserBlend): `holdSteps = max(0, echoes)`
  and the look-back `windowLength = min(ceil(holdSteps)+1, stepCount)`.
- **Time-based** (Bumper/Random and their blends): `holdSeconds = stepOrInterval * max(0, echoes)`.

`echoes = 0` is unchanged from the old integer behaviour everywhere. The range
moved from 0–32 (where one step was 3% of the slider and unhittable) to 0–8, so
an older saved instance reads Echoes back on the new scale and needs it set
once. Full reasoning and the "don't switch it back to `FF_TYPE_INTEGER`" trap
are in `Chaser/CLAUDE.md` → Key implementation details.

## A declared default is part of every saved show

Resolume writes a parameter into the `.avc` **only when its value differs from
the plugin's declared default**. A saved instance that left a control at its
default carries no entry for it, and on load takes **whatever the default is
then**. So changing a declared default silently changes every saved show that
never touched that control — it is a behaviour change, never a tidy-up.

The case that settled it: Scaling (Chaser/Bumper/Random) was declared with
default `1` (Fill) while it was hidden and Fill rendered as Mask. When Fill
became real, keeping default 1 would have re-projected the whole clip into
every slice of the user's saved Chasers that have **no** Scaling entry. It now
defaults to **Mask (0)**, which is what all of them always showed. Don't
"fix" it to match the reference product's Fill default. Before changing any
default, grep `~/Documents/Resolume Arena/Compositions` for that parameter
(`<ParamChoice name="…"`, `<ParamRange name="…"`) to see what the saved
instances actually store. Full write-up: `Chaser/CLAUDE.md` → "Default is
Mask, not Fill".

## Parameter index = panel position: append, don't insert

In FFGL panel order *is* index order (and the slice plugins use no
`SetParamGroup`, which Resolume renders collapsed), so a control inserted mid-panel brings an
older composition back with every later control out of place. Each insert so
far was the user's explicit call over appending the control where it doesn't
belong, and is recorded next to the `PT_` constants. Since the last commit
(`6e2ed91`):

| Plugin | Inserted | Effect on an older composition |
|---|---|---|
| Random | `View` at 1; `Mode`, `Next` at 4–5 | Scaling, Max Slices +1; Speed, Echoes, Sustain, Release +3 |
| Outliner | `View` at 1; `Mode` at 8, `Fill` at 10 | Pattern…Release +1; Width +2; Color…Effect Speed +3 |
| Tiler | `View` at 1 | everything after Project +1 |
| Chaser, Bumper | `Envelope` appended | nothing moves |

Tiler's `Matrix` was appended to the `Mode` option list (value 3), so no
index or value moved. Every plugin added in this round (Sampler, Wiper,
Delayer, the four blends) declares its list **append-only** from now on.

## The Project control is hidden: every instance plays the editor's project (2026-12-08)

The user's call, after comparing with Hybrid Constructs' Chaser (whose plugins
have no project choice at all: they follow the one document open in the app).
The per-instance `Project` dropdown listed every offered project, Resolume drew
it as a row of segments, and it was a trap besides: Resolume stores an option
parameter **by index** (`<ParamChoice name="Project" … value="2"/>`), so any
change to the alphabetical list silently repointed saved shows at another wall.

- In all eleven slice plugins and blends `PT_PROJECT` is still registered at
  its index (0, or 1 in the blends after Opacity), hidden with
  `SetParamVisibility( PT_PROJECT, false, false )` in the constructor, its
  setter ignores the value and its getter returns 0. **Never remove it**: every
  later parameter would move one slot in every saved composition.
  `UpdateProjectDropdownIfChanged` and its list cache are gone;
  `selectedProjectName` stays empty, so `ResolveSequenceFilePath()` is always
  `ChaserSequences.json`. Checked by loading each built bundle through
  `plugMain` (`FF_GET_PRAMETER_VISIBILITY` = 0 for Project, 1 for the rest).
  Whether Arena's panel honours a param hidden from the start is for the user
  to confirm; if it does not, the control is merely inert.
- `SequenceFileParser`'s `ListSequenceProjects` / `SequenceDirStamp` /
  `SequenceFilePathForProject` are left in the eleven byte-identical copies,
  now unused (or called with `""`), rather than touching 22 files.
- The editor dropped the *Offer in the plugins' Project list* tick and
  `exposeToPlugins`; `allProjectPayloads()` returns `[]`, so `server.py` prunes
  the old `ChaserSequences - <name>.json` files on the next healthy save.
- **Known cost:** one composition can no longer drive two walls from two
  projects (`Tivoli_Uros_Tjasa.avc` did: HalaTivoli and LR HalaTivoli). The
  answer is one project holding both walls, split with Views.

## The derived plugin file and its parser

The editor writes `ChaserSequences.json` (the project open in the editor, the
only file the plugins read since 2026-12-08) into
`~/Documents/Resolume Arena/Preferences/`. Top-level keys: `sequences`,
`hiddenSlices`, `views`, `envelopes` (256 opacity samples each) and
`directions` (only slices not on Auto; key absent when all are Auto). Every
plugin parses it with its byte-identical `SequenceFileParser`, which skips
unknown keys — that is what let `directions` be added without touching it:
Wiper and Outliner read `directions` with a second, separate
`DirectionsParser`. `Envelope = Linear` means Sustain/Release; any other entry
hides those two (`SetParamVisibility`). Envelope exists in Chaser, Bumper,
Random, Wiper (where the curve is the band's position, not an opacity) and the
three slice blends; View in Random, Outliner, Tiler, Sampler and RandomBlend.

**Trap: `\uXXXX` escapes.** `server.py` writes JSON with Python's default
`ensure_ascii=True`, so a Slovene slice name such as `Leva č` reaches the
plugin as `Leva č`, while the same name comes out of the Advanced Output
XML (tinyxml2) as raw UTF-8. `SequenceFileParser` used to turn every non-ASCII
escape into `?`, so such a slice **never matched** in sequences, hiddenSlices
or views, in any plugin, silently — it simply never lit. It now decodes
`\uXXXX` fully to UTF-8 (surrogate pairs joined, a lone surrogate becomes
U+FFFD), in all eleven copies. When a slice with a non-ASCII name "does
nothing", check the parser copy before the sequence.

## 1024 slices, and the GPU hit test is the limit

`kMaxSlices` is **1024** in every slice plugin (the `SliceData` texture width,
one column per slice). Slices past it are dropped in file order and **logged
once per distinct count** — a silent cut looked exactly like a parser bug. The
per-frame CPU membership test became per-sequence hash sets
(`cachedStepSets` / `RebuildStepSets`), which took Chaser from 4 ms to
0.2–0.3 ms per frame at 1024 slices.

The remaining cost is the **GPU hit test**, linear in slice count because every
pixel tests every slice until the first hit: **~19 ms/frame at 1024 slices,
~1.8 ms at 80** (Chaser, M3 Pro, 1920×1080). The documented next step is a
coarse spatial grid (cells → candidate slices, uploaded as a second texture);
it touches every copy of the hit test, so it was left as a decision, **not
done**. See `Chaser/CLAUDE.md` → "1024 slices (Phase C)".

## Setters run on another thread: every slice plugin holds `stateMutex`

Resolume calls `SetFloatParameter` on its own threads (the crash report names
**"Input Controller"** for a Project dropdown click; MIDI and OSC go the same
way) while `ProcessOpenGL` runs on the **Render Thread**. The Project setter
(a no-op since the control was hidden, 2026-12-08, but the lock stays for
every other setter) reloaded the sequence file inside the setter (so Pattern/Sequence/View resolve
against the right project on restore), which rebuilds `cachedStepSets` and
the dropdown lists — exactly what the render thread was walking. On
2026-12-02 Arena aborted with both threads inside
`DelayerPlugin::RebuildStepSets()` (`pointer being freed was not allocated` on
one, `vector::reserve` length_error on the other).

Every slice plugin and slice blend (11; not ColorGrade or MaskBlend) now has a `std::recursive_mutex stateMutex` taken at the top of
`ProcessOpenGL`, `SetFloatParameter` and `SetTextParameter`. **Recursive**
because `UpdateProjectDropdownIfChanged()` calls `SetFloatParameter` from
inside `ProcessOpenGL`. `GetFloatParameter` only reads scalars and takes no
lock. Any new host entry point that touches shared state takes the lock too;
any new setter that rebuilds a container is the same bug again without it.

Verified with a stress harness (a host thread flipping Project as fast as it
can while a CGL render thread runs `ProcessOpenGL`, the real plugin classes):
with the lock lines stripped, Chaser, Bumper, Outliner, Tiler, Wiper, Delayer
and the Chaser/Bumper blends crashed on every run (SIGABRT/SIGTRAP within
3–5 s); Random, Sampler and RandomBlend happened not to; with the lock all
eleven survived 11 000–28 000 switches. Delayer's render suite is unchanged
(0 failing scenarios).

## Monitor status files

Eleven plugins (every slice plugin and the three slice blends; not ColorGrade
or MaskBlend) write
`~/Documents/Resolume Arena/Preferences/ChaserStatus/<plugin>-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second, atomically, and delete it in the
destructor; the editor reads them via `GET /api/status`. **Never write into
`Preferences/` itself**: every plugin re-listed its Project dropdown (until it was hidden on 2026-12-08) when that
directory's mtime moves, so a once-a-second file there would re-list projects
once a second in every instance. The subfolder moves only its own mtime.
Numbers are formatted locale-free (a Slovene locale turns `0.42` into `0,42`).
Rules and verification: `Chaser/CLAUDE.md` → "Monitor status files".

## Blend modes are `FF_MIXER`s

`ChaserBlend/`, `BumperBlend/`, `RandomBlend/` and `MaskBlend/` are two-input
`FF_MIXER`s, so Arena lists them in the **Blend Mode** dropdown (layers and
effects), not the effects browser. `inputTextures[0]` is Dest (dry, the layer
below / the effect's input), `[1]` is Src (wet, this layer / the effect's
result), each with its own MaxUV. Arena hides a mixer's parameter 0 and binds
a parameter named `Opacity` to the fader, so **param 0 is always `Opacity`**
and nothing the user needs may sit there. Strength is
`clamp( 2 × Opacity, 0, 1 )`, so 50 % (what Hybrid Constructs tells users to
set) and 100 % (the default) are both the full blend. None of it has been
loaded in Arena yet; the Dest/Src order on an *effect's* blend is inferred, not
measured. `ChaserBlend/CLAUDE.md` has the sources and "What to check first in
Arena".

## Sequence Editor (companion web app)

One-time: `Chaser/SequenceEditor/install.sh` installs a `chaser` command and
`~/Applications/Chaser Sequence Editor.app` — a real Cocoa app (WKWebView on
the local server) with its own Dock icon. `chaser` opens it; `chaser --help`
lists the rest.

Since 2026-12-08 the editor follows Hybrid Constructs' layout: **Views** is
its own page on the mode rail (view list, then that view's slices with a
sentence saying what the eye means; a click on the wall adds or removes a
slice), the Sequences sidebar holds only sequences, the step bar names the
current sequence in every mode with a strip (`‹ ›`, `↑`/`↓`; Factory lost its
own sequence picker), **New** makes a sequence without asking for a name (as
long as the current one, else 16 steps, so Step keeps the same tempo across
them) and a line on top of the wall says what a click does now. See
`Chaser/CLAUDE.md` → "Editor: Views page and the first click".

Sequences the user authors by hand also store **position anchors** — where on
the wall each clicked slice was at the time — so moving slices in Arena can
re-resolve every step to the slice nearest its original place instead of
chasing stale names. Refresh offers it; `⋯` → *Remap to current positions…*
in the Sequences sidebar runs it on demand. See `Chaser/CLAUDE.md` → "Position anchors".
Note that this remap is legitimately a no-op when slices only nudged and none
swapped places — a no-op there is the *correct* answer, not a failure.

The same canvas has a second mode: **Pixelmap**, which draws every slice as
an LED test card and exports the wall as a PNG. It touches no plugin — it is
an image made in a browser and written to disk. `SLICE_DEFAULTS` in
`static/pixelmap.js` is deliberately **the user's own working setup**, not
neutral house style, so every new project starts out looking like his current
one; the harness must therefore pin its own baseline rather than assert those
values. See `Chaser/CLAUDE.md` → the pixelmap sections.

Read `Chaser/CLAUDE.md` → "Launching the editor" before touching any of it.
Two non-obvious constraints are load-bearing:

- The bundle executable **must** be a compiled binary. A shell script gets
  denied by TCC on `~/Documents` with no prompt, and would have no Dock icon.
- All four `WKUIDelegate` methods **must** stay implemented. Unimplemented,
  `alert`/`confirm`/`prompt` are no-ops that make half the editor's buttons
  do nothing, and a missing `runOpenPanelWithParameters` means the Logo
  button never opens a file picker — which presented as "I can't upload the
  logo" and looked like a server bug. Its Cancel must hand back `nil`, not
  `@[]`, or reselecting the same file fires no change event.

File drops are swallowed at **window** level, not on the canvas: a drop the
page doesn't handle makes the web view navigate to the file, replacing the
editor with a bare image and no way back except relaunching.

**Debugging rule:** when something in that window does nothing *at all*,
suspect a missing `WKUIDelegate` method before the JS. Check the server first
— an untouched `ChaserAssets` proves the request never left the window.

`Chaser/CLAUDE.md` also records several testing traps that produce convincing
false negatives.

## Communication norms (applies to all plugins)

- The user writes in Slovenian; respond in whatever language they use.
- The user does all in-Resolume testing (often with screenshots) and reports
  back — treat their description of on-screen behavior as ground truth over
  your own reasoning about the shader/code. After any shader change, remind
  them to remove/re-add the effect (or restart Resolume) — disk-loaded
  shaders only reload at `InitGL`, which runs once per instance load.
- **What they see is ground truth; what they think caused it is a hypothesis.**
  "The plugin is playing the old slice positions" turned out to be a mirrored
  Y axis in the shader. Both readings fit the words exactly and lead to
  completely different fixes, so reproduce the geometry numerically before
  choosing one. When on-screen positions are the complaint, **ask for a
  screenshot of Resolume's output with slice outlines visible** and measure
  the lit rectangles against the XML — that single image settled a question
  several rounds of reasoning could not.
- Prefer researching Resolume/FFGL-specific behavior (WebSearch/WebFetch:
  Resolume forums, resolume.com/support docs) over guessing when the
  question is host-specific.
- Commit with detailed messages explaining the *why*, matching the existing
  `git log` style.
- **"Commit this" means this, not everything staged.** Work sits staged in
  the index here for long stretches — the whole five-plugin restructure was
  staged and uncommitted across several sessions. `git add -A && git commit`
  would bundle it with whatever was just finished. Split by subject instead
  and use a pathspec-limited commit (`git commit -- <paths>`) so unrelated
  staged work stays where it is, and say plainly what was left out.
