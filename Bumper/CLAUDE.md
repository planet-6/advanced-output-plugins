# Bumper — native FFGL plugin for Resolume Arena (macOS)

Sibling of `../Chaser/`, built from the same [Hybrid Constructs Chaser
suite](https://hybridconstructs.com/support/chaser/plugins/) documentation
("Bumper" section). Same "read Advanced Output XML from disk, one instance
covers the whole wall" architecture, but a hands-on percussive transport
instead of an animatable Step param: Next/Previous tap buttons, a Blast
auto-advance, and an Auto Reset idle timer — read `../Chaser/CLAUDE.md`
first for the shared foundation (XML/JSON parsing, rotated-quad rendering,
mtime-gated live reload) before this file, which only covers what's
different.

This folder is a **standalone CMake project**, sharing only the repo-root
FFGL SDK/tooling with the sibling plugins (`../SliceEdge/`, `../Chaser/`,
`../Random/`) — never source code. `ScreenSetupParser.{h,cpp}`,
`SequenceFileParser.{h,cpp}`, and the shader pair are **deliberate verbatim
copies** of Chaser's, not shared/linked — a bug fix in the XML parser needs
to be applied here too if it applies. This was an explicit choice (asked
and confirmed) over a shared "ChaserCore" library, to keep every plugin's
build 100% independent of the others.

## What's different from Chaser

- **No animatable Step param.** Instead: `Next`/`Previous` (`FF_TYPE_EVENT`
  momentary buttons — see `vendor/ffgl/source/lib/ffgl/FFGL.h:420` and the
  SDK's own usage pattern in
  `vendor/ffgl/source/plugins/Events/FFGLEvents.cpp:47,72-75`), `Blast`
  (boolean — while held, auto-advances at `Blast Speed` steps/sec), and
  `Auto Reset`/`Reset Delay` (snaps back to step 0 after N idle seconds).
- **Has its own instance-local clock.** Unlike Chaser (zero internal clock,
  fully externally driven), Bumper genuinely needs to track real elapsed
  time (since last button press, for Blast pacing and Auto Reset) — but
  this is `std::chrono::steady_clock::now()` called directly per-instance,
  **not** a shared/static clock like SliceEdge's old `SharedClock`. There's
  only ever one Bumper instance per wall, so there's no cross-instance sync
  problem to solve, just per-instance "when did I last change step"
  bookkeeping.
- **`Fade Speed` replaces `Speed`/`Fade Time`.** Denormalizes to a per-step
  envelope duration in seconds (`kFadeDurationMin=0.1s`..`kFadeDurationMax
  =4.0s`, inverted so higher param = faster = shorter). Combined with
  `Echoes`, gives `envelopeWindowSeconds = fadeStepDurationSeconds * (1 +
  Echoes)`.
- **Sustain/Release envelope uses real elapsed time, not a synthetic
  fraction.** Chaser could compute `t` directly from its animatable Step
  param's fractional part. Bumper has no such continuous position, so it
  keeps a `stepHistory` deque (most-recent-first, pruned by age — see "Step
  history" below) of `(stepIndex, timestamp)` pairs — every Next/Previous/Blast-tick/Auto-Reset
  pushes a new entry — and for each slice, walks backward through that
  history (bounded by `age > envelopeWindowSeconds`) looking for the most
  recent step where it was active, then applies the identical Sustain/
  Release curve math as Chaser using `t = age / envelopeWindowSeconds`.
- **`Envelope`** (index 14, after Release, so nothing moved): `Linear` =
  Sustain/Release as before, or a curve authored in the editor. The curve
  replaces only the final fade — the hold before it is unchanged — and is
  sampled at the fade's progress 0..1 through one Fade Speed duration.
  Sustain/Release are hidden while a curve is selected. Same `HitGate()` as
  Chaser's (seconds here); see `../Chaser/CLAUDE.md` → "Envelope and View".
  No `View`: a sequence already says which slices light.
- Pattern/Sequence File membership logic (`isActiveAt`, `WindowStart`,
  `InWindow`, `Hash`, `Split`, `Trim`, the mtime-gated reload, filter/sort/
  cap) is a **verbatim copy** of Chaser's — only the *position* (`Step`
  param vs. `stepHistory`) differs, not the membership rules.
- **Every slice hidden ("Hide all") draws BLACK** (2026-12-13). Before, the
  filter left zero slices, which fell into `SliceCount 0`, the shader's
  deliberate "nothing loaded" passthrough, so hiding everything showed the
  whole unmasked clip: the opposite of what was asked. Now, when the file has
  slices but none is visible, the plugin uploads Random's **never-hit column**
  (a 1 px quad at (-10,-10), opacity 0) with `SliceCount 1`, so every pixel
  takes the "outside every slice" path (opacity 0). No shader change. Logged
  once per transition (`Bumper: all N loaded slices are hidden in the editor;
  the wall is drawn black` / `slices visible again`), and the status file
  carries `allHidden: 1` while it holds. Zero slices loaded still passes the
  clip through. Leaving the state logs `slices visible again` only when slices really became
  visible; if the screen setup dropped to 0 slices instead, it logs `no slices
  loaded any more (were all hidden); the clip passes through`.
- **Load problems are named in the log, not hidden in a count.** A readable
  screensetup file that is not valid XML logs `Bumper: screensetup PARSE FAILED:
  <file> -- 0 slices, ...`; an `AdvancedOutput.xml` whose `presetFile` points at a
  preset that is in neither `Presets/Advanced Output/` nor `Presets/screensetup/`
  logs `Bumper: preset '<name>' (presetFile in <file>) not found (or not valid XML) in <both paths>`
  (from `MissingPresetInfo`, the optional last argument of the parser copy). A
  sequence file that fails to parse logs `Bumper: sequence file PARSE FAILED: <file>`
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

## 1024 slices (Phase C)

`kMaxSlices` is 1024 (was 256), truncation is logged once instead of silent,
and step membership goes through `cachedStepSets` (hash sets rebuilt with
every reparse) via the same templated `IsSliceActiveInStep` as Chaser's. This
plugin needed it most: every slice walks every live `stepHistory` entry, and
with all 40 live at 1024 slices the old string scan cost **20 ms/frame** of
CPU (now 0.3 ms). Full numbers and the (unfixed) GPU cost:
`../Chaser/CLAUDE.md` → "1024 slices".

## Step history: pruned by age, walked once per distinct step (Phase D)

- **The 40-entry cap is gone; the history is pruned by AGE.** Every frame,
  entries older than the fade window (`hold + one Fade Speed duration`) are
  dropped — they can never light anything again. The cap of 40 was a real
  bug, not just a limit: "a step that falls off the end is at least 40 steps
  old" (what this file used to say) is true, but 40 steps is *not* old at high
  Blast rates. Blast 20 steps/s with Echoes 8 and the slowest Fade Speed keeps
  a 36 s window alive, i.e. ~720 live steps, and everything past entry 40 was
  cut while still fading. `kHistoryCap` (4096) is now only a backstop — the
  same fix `../Random/` made for Manual Next. Corollary, as there: shortening
  the window (Fade Speed up, Echoes down) and lengthening it again does not
  bring back steps that fell out in between.
- **The per-slice walk is deduplicated by step.** Only the newest entry for
  each distinct (wrapped) step can ever be a slice's hit — a slice in step `s`
  matches `s`'s newest entry before any older one — so the gate loop walks a
  list of at most one entry per sequence step (`liveSteps`), not the whole
  history. Without this, removing the cap would have been a performance bug:
  at 1024 slices, 720 live steps and a one-slice-per-step chase (~1000 slices
  in no step, each walking everything) the whole-history walk measured
  **61 ms/frame** as the plugin was then built (no optimisation flags — see
  below) and 2.9 ms at `-O2`; deduplicated it is **1.2 ms** (0.07 ms).
  Same answer bit for bit: the scratch test checks it against the old walk
  over 150 random histories (`scratchpad/phaseD1/plugin_tests`, which also
  fails 7 history checks against the pre-Phase-D source, as it should).
- **The plugin used to build unoptimised** (`CMAKE_BUILD_TYPE` empty, so
  `-O0`), which is why the numbers above were measured both ways. Fixed in
  Phase D5 for every plugin: `CMakeLists.txt` now defaults to `Release`
  (`-O3`). See `../Chaser/CLAUDE.md` → "Builds are Release by default".

## Scaling: Mask / Fill / Stretch (Phase D)

`Scaling` (index 1) is visible and works, identically to Chaser's: `bumper.frag`
carries a verbatim copy of `ScaledSample()`/`InvBilinear`, and the plugin only
uploads `uniform int Scaling`. Mask is byte-identical to before; the default
is **Mask**, not the reference product's Fill, because saved compositions
omit a parameter at its default and would otherwise switch to Fill on load.
Maths, traps and the verification table: `../Chaser/CLAUDE.md` → "Scaling:
Mask / Fill / Stretch (Phase D)". Shader change → remove/re-add the effect.

## Shared-with-Chaser bug fixes applied here

- **Y flip in the fragment shader** (`shaders/*.frag`): `pixelPos` must be
  `vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx`. OpenGL's `uv` origin is
  bottom-left, Resolume's `InputRect` is top-left; without the flip every
  slice is mirrored about the composition's horizontal centre line. Invisible
  on a vertically symmetric test wall, which is why it survived so long. See
  `Chaser/CLAUDE.md` -> "Key implementation details" for the full write-up.

## Excluded on purpose (don't re-propose)

- **No `Screensetup Path`/`Sequence File Path` text params** — same
  reasoning as Chaser (see `../Chaser/CLAUDE.md` architecture history #4):
  the real product's panel has no such fields, `ResolveScreensetupPath`/
  `ResolveSequenceFilePath` always resolve the standard location.

- Everything already excluded for Chaser (no live Slice-geometry API, no
  Blend Mode param, no View param —
  Views exist since Phase B but only Random and Sampler use them) — see
  `../Chaser/CLAUDE.md`.
- **No shared library with Chaser/Random** — confirmed, full independence
  chosen deliberately (see top of this file).
- **Blast as a single fixed-length auto-run** was considered and rejected
  in favor of "auto-advance while held" — more flexible for live use
  (build a climax, release when it peaks), matches how a boolean param
  naturally maps to MIDI/OSC toggle control too.

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target Bumper
cmake --build build --target install_dev
```

Same shader-reload caveat as Chaser (remove/re-add the effect after a
shader edit); same live mtime-reload for the screensetup XML and (in
Sequence File mode) the sequence JSON.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/Bumper-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Fields: project, sequence, pattern, envelope, stepIndex (the transport's current step, wrapped), stepCount, slices, geometryFile, and `allHidden: 1` only while every loaded slice is hidden (absent otherwise). **No `step`** — there is no Step parameter.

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
