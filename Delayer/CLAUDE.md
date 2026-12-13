# Delayer — native FFGL plugin for Resolume Arena (macOS)

Shown in Resolume as **"Planet 6 Delayer"** (exactly 16 characters, the FFGL
name limit), ID **`P6DL`** (never change the ID — saved compositions reference
the effect by it, see the root `CLAUDE.md`).

**The chosen sequence's step index becomes a time offset.** The slices of the
first step show the input as it is, each later step shows it progressively
later, and the last step shows it `Delay` late. On an L-R pattern that turns
any clip into a wave rolling across the wall.

Built from the Hybrid Constructs Chaser suite documentation ("Delayer", see
`hc_research/docs_reference.md` §4.8 in the session scratchpad that built it).
Sibling of `../Chaser/` — same "read the ScreenSetup XML from disk, one
instance covers the whole wall, mtime-gated live reload" foundation, same
`ChaserSequences.json`, same Project / Pattern / Sequence dropdown rules.
**Read `../Chaser/CLAUDE.md` first** for that foundation; this file only covers
what's different. The newest sibling built the same way is `../Wiper/`.

## The panel

Flat, no groups, in this order (= FFGL index order, = what a saved composition
stores — **append, never insert**, once a composition with Delayer exists):

| # | Param | Type | Notes |
|---|---|---|---|
| 0 | Project | option | hidden and ignored since 2026-12-08 (root `CLAUDE.md`) |
| 1 | Pattern | option | `Off` + generated patterns; wins over Sequence |
| 2 | Sequence | option | user sequences; `All Slices` when there are none |
| 3 | Delay | 0..16, default 1 | delay of the LAST step, in `Unit`, real units (`AddRangedParam`) |
| 4 | Unit | option | `Frames` / `Seconds` (default) / `Beats` |
| 5 | Quality | 0..100 %, default 75 | resolution of the delay history, real units |
| 6 | Reverse | bool | play the sequence backwards |
| 7 | Auto Reset | 1..60 min, default 1 | flush the history after the host stopped calling this long |
| 8 | Show Original | bool | the clip outside the slices instead of black |

**No `Scaling`.** The reference has Fill/Mask (and says its Fill mode "scales
its buffers to your largest active slice"). Chaser/Bumper/Random have real
Fill/Stretch since Phase D, but Delayer — like Wiper — was built without the
slot.
Adding Fill one day means appending a param, not shifting any.

**One Delay range for three units.** FFGL has no range-change event (the SDK's
`FF_EVENT_FLAG_RANGE` is commented out in `FFGL.h`), so the range cannot follow
`Unit`. 0–16 keeps the useful values of each on a draggable stretch of the
slider — a few frames of ripple, 0.5–4 s, 1–8 beats — instead of a 0–120 range
where the seconds that matter are 3 % of the travel (`../ColorGrade/CLAUDE.md`
→ "Why the ranges are narrow"). Frames tops out at 16, which is the honest
cost of that choice; if the user wants long frame delays, the fix is a wider
range, decided with him, not a per-unit scale factor hidden behind "real
units". The slider's **display name follows Unit** — `Delay (frames)`,
`Delay (s)`, `Delay (beats)` — via `SetParamDisplayName` (raises
`FF_EVENT_FLAG_DISPLAY_NAME`; safe from a setter, it only flags a pending
event). *Not yet confirmed in Resolume that the label updates live*; the param
name stays `Delay` regardless, so nothing depends on it.

`Delay` is the reference's "max delay"; there is no separate max. Lowering it
never reallocates anything (see "Growing without stutter"), so animating it
downward is free and animating it upward is free once it has been at its peak
once.

## What a frame looks like

- **Step k of N plays `Delay × k / (N−1)` late** (k = 0 for the first step).
  Two steps: first live, second fully delayed. One step — and `All Slices`,
  which is one step holding the whole wall — means **nothing is delayed**.
  That is the honest reading of "the first step has no delay", not a bug; pick
  a Pattern (L-R …) or a sequence with several steps.
- **A slice in several steps uses the first** (in play order). **Reverse is the
  reversed sequence**, exactly as the reference words it ("equivalent of a
  reverse-order sequence"): the play order runs last step → first, and the
  first containing step *in that order* wins. A slice in written steps 0 and 2
  of 5 is therefore live forwards and at position 2 reversed — not at position
  4, which is what "mirror the forward position" would give. The render harness
  has exactly that slice (`R0`).
- **A slice in no step behaves like outside every slice**: black, or the clip
  with Show Original. Chaser's mask semantics — the sequence says which slices
  take part — and it gives the user both readings without a param. (The
  alternative, "undelayed", was considered; it makes a sequence that leaves
  slices out indistinguishable from one that puts them in step 1.)
- **Age 0 is the live input at full resolution**, not a history frame. So the
  first step is always sharp; delayed steps are at `Quality`. At 75 % on a 1-px
  detail the difference is visible — that is what Quality is for.
- **Not enough history yet** (just added, just reset, or capped by the budget):
  the slice shows the **oldest frame held**, never black. So right after a
  start the delayed slices sit on the first frame for up to `Delay`, then
  start moving — a freeze, not a flash.
- **No slices loaded at all**: the clip passes through untouched (Chaser's
  rule), so a missing XML reads as "no effect", not as a black wall.
- Hidden slices (the editor's `hiddenSlices`) are dropped from the hit test and
  read as outside. **That holds when every slice is hidden too** ("Hide all",
  2026-12-13): before, zero visible slices fell into the `SliceCount 0`
  passthrough above, so hiding everything showed the live clip whatever Show
  Original said. Now, when the file has slices but none is visible, the plugin
  uploads one never-hit column (a 1 px quad at (-10,-10), `kShowNothing`) with
  `SliceCount 1`, so every pixel takes the "outside every slice" path (Show
  Original or black). No shader change. Logged once per transition (`Delayer:
  all N loaded slices are hidden in the editor; ...` / `slices visible again`);
  the status file carries `allHidden: 1` while it holds. Leaving the state logs `slices visible again` only when slices really became
  visible; if the screen setup dropped to 0 slices instead, it logs `no slices
  loaded any more (were all hidden); the clip passes through`.
- **A history slot that can't be located shows the live frame, loudly.** If
  `LocateSlot` ever fails for a slice's frame (a slot past the allocated
  chunks; it should not happen), the slice still falls back to the live frame,
  but one log line per transition names the slot, age, chunk count, capacity
  and how many slices fell back (`Delayer: history slot S (age A) not in any
  chunk ... -- K slice(s) show the LIVE frame instead of the delayed one`), and
  another when slots resolve again.
- **Load problems are named in the log, not hidden in a count.** A readable
  screensetup file that is not valid XML logs `Delayer: screensetup PARSE FAILED:
  <file> -- 0 slices, ...`; an `AdvancedOutput.xml` whose `presetFile` points at a
  preset that is in neither `Presets/Advanced Output/` nor `Presets/screensetup/`
  logs `Delayer: preset '<name>' (presetFile in <file>) not found (or not valid XML) in <both paths>`
  (from `MissingPresetInfo`, the optional last argument of the parser copy). A
  sequence file that fails to parse logs `Delayer: sequence file PARSE FAILED: <file>`
  instead of the old `loaded 0 sequence(s)`, which a valid empty file also
  printed. The fallback behaviour itself is unchanged (0 slices = passthrough,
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

## Units and time

All timing is decided once per frame in C++ (`src/DelayMath.{h,cpp}` — free
functions plus `History`, no GL, no plugin state, so `tools/test_delayer.cpp`
drives the exact code the plugin runs).

- **Frames** is exact: a slice `k` steps in looks `round(Delay × k/(N−1))`
  captured frames back. Independent of the frame rate — and therefore of time:
  at 30 fps the same setting is twice as long as at 60.
- **Seconds** and **Beats** are looked up **by capture time**: each history
  frame carries the instance clock's time when it was captured, and a slice
  shows the frame whose time is nearest `now − delay × fraction` (ties to the
  newer frame). No frame rate enters the lookup, so a wobbling fps doesn't make
  the delay jitter by a frame. The frame rate (an exponential average of the
  intervals between `ProcessOpenGL` calls, intervals over 1 s ignored) is only
  used to size the history.
- **Beats** use the host BPM: `CFFGLPlugin::bpm`, filled by `SetBeatInfo` from
  `FF_SET_BEATINFO` (`vendor/ffgl/source/lib/ffgl/FFGL.cpp`), which Resolume
  sends. No BPM param was needed. The SDK initialises `bpm` to 120, so a host
  that never sends it gets 120; NaN / ≤ 0 also read as 120 and the value is
  clamped to 1–999 (`SanitizeBpm`) — a broken BPM must never become an infinite
  delay.
- **Auto Reset**: if more than `Auto Reset` minutes passed since the previous
  `ProcessOpenGL`, the history is flushed before the frame is captured (logged:
  `no frame for X min … stale frame(s) flushed`). Without it, a layer stopped
  for an hour and started again would play an hour-old frame on its delayed
  slices. A pause shorter than the threshold keeps the history on purpose — in
  Frames mode the delayed slices then continue from before the pause.

## The GPU history

Every frame the input is drawn (a one-texture copy shader,
`shaders/delayer_capture.frag`) into one layer of the history; then **one
full-screen pass** (`shaders/delayer.frag`) finds each pixel's slice and
samples that slice's frame. Every delay step is in the same draw — the
reference's "all delay steps get submitted in one batched draw call".

- **Storage**: up to 10 `GL_TEXTURE_2D_ARRAY` **chunks** (`kMaxChunks`), RGBA8,
  at `Quality` × the viewport. Each chunk is on its own texture unit (2–11;
  0 = input, 1 = `SliceData`) and the shader picks one with a constant-index
  `if` chain — **never a sampler array indexed per pixel**: GLSL 4.10 only
  allows dynamically uniform indices into sampler arrays, and neighbouring
  slices routinely live in different chunks. Unused units get a 1×1×1 dummy
  array so no sampler ever reads an unbound unit.
- **Slots and order**: `delay::History` keeps the physical slots newest-first
  with their capture times. A free slot is used while there is one; once full,
  the oldest frame's slot is recycled. With all slots added at once that is
  exactly a ring (frame n in slot n mod capacity — unit-tested); with slots
  added later the order stays continuous because new slots are used before
  anything is recycled.
- **`SliceData`** (RGBA32F, one column per slice, max 1024, 3 rows):
  `x0 y0 x1 y1` / `x2 y2 x3 y3` / `show, chunk, layer, age`. Slices uploaded
  **smallest quad first** (first-match-wins hit test, so a nested slice wins
  inside itself), same as every sibling. A texture, never uniform arrays — the
  4096-component trap in `../Chaser/CLAUDE.md`.
- **Y flip only in the hit test.** `pixelPos = vec2(uv.x, 1 − uv.y) ×
  CanvasSizePx` as in every sibling (root `CLAUDE.md`). The history layers keep
  the input's own orientation and are sampled with the **unflipped** `uv`,
  exactly like the input — flipping that too would show every delayed slice
  upside down while its outline stayed right, a different bug from the mirror
  the root file warns about. The harness checks both (a vertical gradient in G
  must match row by row in delayed slices).
- The capture pass uses its own FBO and viewport and restores the host's FBO,
  viewport and blend state (blending is switched off while capturing: a host
  that leaves it on would otherwise blend each new frame into a recycled old
  one). The harness asserts FBO binding and viewport after every frame.

### Growing without stutter

- **Raising Delay** adds chunks — **at most one per frame**, sizes doubling
  (4, 8, 16, 32 … layers, capped by the GL layer limit and by what's left of
  the budget). Nothing is ever copied, so the cost is one allocation, and a big
  jump spreads over a few frames. Doubling keeps the waste ≤ 2× and the chunk
  count small. During those frames the deepest slices show the oldest frame
  held — which is also all that exists, since older frames were never stored.
- **Lowering Delay** frees nothing. The storage stays at its high-water mark
  until Quality or the viewport changes or the instance is reloaded. That is
  the trade-off that makes animating Delay free; it is also why a Delayer once
  pushed to 16 s keeps its memory. Shrinking was left out deliberately (it
  needs the same copy as a Quality change).
- **Quality / viewport changes** need a new resolution, so the whole history
  is **copied** into new chunks (one `glBlitFramebuffer` per frame held, linear
  filter) and the old ones freed — **no flush**, the delay carries on. This is
  the one deliberate stall, so it waits until the wanted size has stood still
  for **0.25 s** (`kResizeSettleSeconds`): dragging Quality must not reallocate
  gigabytes every frame. Until then capture continues into the old storage —
  it is sampled in normalised `uv`, so a different resolution still lines up.
  A **Unit** change needs nothing at all: the history is time-stamped either
  way.
- Allocation failure (`GL_OUT_OF_MEMORY` or any GL error from `glTexImage3D`)
  is logged once and the history simply stays as deep as it is; it is retried
  after the next Quality / viewport change. Never `FF_FAIL` from a frame.

Allocation is not free: on the M3 Pro a 2 GB `glTexImage3D` took 120–490 ms
in a probe (`scratchpad/phaseD3/probe/`). That is what the per-frame chunk
cap and the Quality debounce are for.

### VRAM budget — the maths

`bytes = width × height × 4 × frames` at the Quality-scaled size. **Budget:
2 GiB per instance** (`kVramBudgetBytes`). Above it the depth is **capped,
never refused**, with a log line naming the numbers:

```
Delayer: Delay needs 134 frames of history at 3840x2160 (31.6 MB each = 4.14 GB),
over the 2 GB per-instance budget -- capped at 64 frames (~1.07 s at 60 fps).
Lower Quality or Delay for the full delay.
```

The reference's own warning — "two seconds of delay at 3840×2160@60 will chew
up 4 GB of VRAM … per instance" — is the same arithmetic (120 × 33.2 MB ≈
4 GB). What fits in 2 GiB at 60 fps:

| composition | Quality | per frame | frames | seconds @60 |
|---|---|---|---|---|
| 1920×1080 | 100 % | 7.9 MiB | 258 | 4.3 |
| 1920×1080 | 75 % (default) | 4.4 MiB | 460 | 7.7 |
| 1920×1080 | 50 % | 2.0 MiB | 1035 | 17 |
| 3840×2160 | 100 % | 31.6 MiB | 64 | 1.07 |
| 3840×2160 | 50 % | 7.9 MiB | 258 | 4.3 |

The structural cap is `kMaxChunks × GL_MAX_ARRAY_TEXTURE_LAYERS` (10 × 2048 on
the M3 Pro); with Delay ≤ 16 s that is never the binding limit. The budget is
per **instance**: two Delayers can hold 4 GiB. It is a constant, not a param —
a VRAM knob nobody can see the effect of is a support question waiting to
happen; Quality is the knob.

**Not done: the reference's atlas.** Its Mask mode "packs all active slices
into a single atlas", i.e. it stores only the pixels of slices that are
actually delayed. Delayer stores the whole composition. On a wall that covers
most of the composition the difference is small; on a sparse one it is large.
An atlas would mean per-slice packing + an inverse map in the shader — a
deliberate future decision, not a tidy-up.

## Deliberate copies

`src/ScreenSetupParser.{h,cpp}` and `src/SequenceFileParser.{h,cpp}` are
byte-identical copies of `../Chaser/`'s (md5 equal at creation);
`shaders/delayer.vert` is `chaser.vert`; `Cross2`/`PointInQuad` are Chaser's,
verbatim. tinyxml2 is **two plain committed files** under `vendor/tinyxml2/`,
following Outliner/Tiler/Wiper — no `.gitmodules` entry for this folder. A fix
to the ScreenSetup parsing has to be applied to **every** copy — eleven, all
md5-equal, when this was written; `md5 -q */src/ScreenSetupParser.cpp` from the
repo root lists them.

Delayer passes no `views`/`envelopes` to `ParseSequenceFile` — it has neither
control.

## Excluded on purpose (don't re-propose without asking)

- **Fill scaling** — see "The panel".
- **A separate Max Delay** param — Delay *is* the max; storage only grows.
- **A BPM param** — the host's BPM arrives through `SetBeatInfo`.
- **Freeing memory when Delay drops** — see "Growing without stutter".
- **A user-facing VRAM budget** — see the budget section.
- **Groups** (`SetParamGroup`) — the repo's flat-panel convention.

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target install_dev   # symlinks into ~/Documents/Resolume/Extra Effects
tools/run_tests.sh                         # DelayMath unit tests (201 checks)
```

Same shader-reload caveat as every plugin here: `shaders/` is read from disk
only in `InitGL`, so **remove and re-add the effect** (or restart Resolume)
after a shader edit. The XML and the JSON live-reload within a frame.

`tools/run_tests.sh` builds with UBSan and libc++'s debug hardening;
AddressSanitizer is opt-in (`DELAYER_ASAN=1`) for the dyld hang described in
`../Wiper/CLAUDE.md`.

## Verifying without Resolume

Verified offscreen before the user ever loaded it, with the root `CLAUDE.md`'s
method — but over **many frames**, since a delay is invisible in one: the real
plugin class (constructor → setters by name → `InitGL` → `ProcessOpenGL` into
an FBO, frame after frame → `DeInitGL`) against a fake `$HOME`. The only
substitution is `NowSeconds()`, which is `protected virtual` for exactly this:
the harness subclass returns exact frame times (n / fps), so Seconds and Beats
are checked to the frame. Nothing in the plugin overrides it.

**The input encodes the frame number**: R = frame number, G = a top-to-bottom
gradient, B = a 1-pixel checkerboard. So in the output R says *which past
frame* a pixel came from, G proves the delayed frame isn't flipped, and B shows
the history's resolution (the checker survives at Quality 100 and averages to
grey below it).

The wall is **not vertically symmetric**: five columns and a second row in the
top half, a 30°-rotated slice, a nested pair (inner listed last, so only the
smallest-first sort makes it win), a slice in no step and a hidden slice in the
bottom half. The expected age of every slice is written **by hand** per
scenario; the harness does its own point-in-quad, skips 1-px edge pixels, and
checks every other pixel.

| case | result |
|---|---|
| Frames, Delay 12, 5 steps | every slice exactly frame n − {0,3,6,9,12}; G exact, checker exact |
| Reverse | mirrored ages; the slice in steps 0 and 2 at position 2, not 4 |
| Seconds 0.2 s @60, Beats 0.5 @150 BPM, Beats 0.5 @75 BPM | same ages / doubled ages, to the frame |
| Seconds 0.22 s @30 fps | nearest capture time: 0, 2, 3, 5, 7 |
| Quality 50 / default 75 | history 960×540 / 1440×810; delayed checker contrast 0.5 (vs 127.5), live slices still exact |
| Show Original | outside, no-step and hidden slices = the current clip, exactly |
| 6 frames after start | deeper slices clamp to frame 0 |
| Pattern L-R | Pattern wins over Sequence; slices in no step black |
| 2-step sequence; no sequences at all | first live / second full delay; everything live |
| Delay 4 → 12 at frame 30 | chunk added, ages exact 10 frames later (order kept across growth) |
| Quality 100 → 50 at frame 40 | one "history resized" ~0.25 s later, history **kept** (no flush), ages exact |
| Quality dragged every frame | no reallocation at all while it moves |
| 61 s gap, Auto Reset 1 min | flushed and logged; deeper slices clamp to the first new frame |
| 50 s gap, Auto Reset 1 min | not flushed; ages reach back across the gap |
| 3840×2160, Delay 2 s, Quality 100 | capacity 64 (2 GiB), chunks 4+8+16+32+4, budget line logged |
| viewport 1920×1080 → 1280×720 (`Resize`) | history 1440×810 → 960×540, 28 frames kept |
| every frame | `ProcessOpenGL` FF_SUCCESS, no GL error, host FBO and viewport restored |
| outside every slice | 0 wrong pixels (no bleed) |

Three **controls** prove the scoring can fail: the forward frame scored
against the reverse expectations, the forward frame Y-mirrored, and the
Quality-50 frame scored as if full resolution — all three fail. Cost on the
M3 Pro, 1080p, 11 slices: ~1–2 ms a frame for capture + delay pass including
the `glFinish` round trip. Harness, wall generator and outputs:
`scratchpad/phaseD3/` (`run_all.sh` rebuilds and reruns everything).

`ptest` (the shared parameter-table check): 9 params, Delay / Quality / Auto
Reset ranged, every default and the host echo round-trip, 0 failures.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/Delayer-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Fields: project, sequence, pattern (the
labels Resolume shows), slices, geometryFile, `delay` = the current maximum
delay **in seconds** whatever the unit (`DelaySeconds()`: Frames convert with
the measured frame rate, Beats with the host BPM), and `unit` = the Unit
dropdown's label (`Frames`/`Seconds`/`Beats`). No step fields: Delayer has no
step.

`effectiveDelay` (added 2026-12-13, fixed after review) is the delay in
seconds the **most-delayed slice actually shows right now**. The per-slice
loop records `maxFractionInUse`, the largest `StepFraction` among slices that
are in some step, and `delay::EffectiveDelaySeconds()` takes now minus the
capture time of the frame the same code picks at that fraction (Frames:
`FrameAge`, Seconds/Beats: `AgeForTime`), clamped to the oldest frame held.
So it is **0 when no slice is delayed**: no sequence, a one-step sequence
(`StepFraction` is 0 there, every slice is live), every slice hidden, Delay 0,
or one history frame or none. With a multi-step sequence it is below `delay`
while the history is not deep enough yet (just added, just reset, capped by
the VRAM budget, or after an allocation failure). The status block therefore
runs after the per-slice loop. Unit-tested in `tools/test_delayer.cpp`
(including the no-sequence and half-fraction cases). `delay` keeps its old meaning (the requested
maximum) for compatibility. `allHidden: 1` appears only while every loaded
slice is hidden.

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic;
locale-free numbers; never throws) and the verification:
`../Chaser/CLAUDE.md` → "Monitor status files". `src/StatusWriter.h` is a
byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; before that this bundle was built at `-O0`
like every sibling. See `../Chaser/CLAUDE.md` → "Builds are Release by
default".

## Communication norms

Same as `../Chaser/CLAUDE.md` — the user writes in Slovenian, does all in-app
testing and reports back with screenshots. What he sees is ground truth; what
he thinks caused it is a hypothesis. "Delayer does nothing" is most often a
one-step selection (`All Slices` with no sequences, or a one-step sequence —
nothing is delayed by definition) or Delay 0; "the delay is too short" is
often the budget cap — check the log line before the code. "The delay lands
on the wrong slices" is, as everywhere here, first a Y-mirror question: compare
the per-slice log lines (`Delayer:   slice[i] … quad(…)`) against Arena.
