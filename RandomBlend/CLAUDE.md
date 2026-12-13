# RandomBlend — Random as a Resolume BLEND MODE (FFGL mixer, macOS)

Standalone CMake project, same rules as every plugin here. Built together with
`../ChaserBlend/`, `../BumperBlend/` and `../MaskBlend/`. **Read
`../ChaserBlend/CLAUDE.md` first.** It has the full research table with
sources, the Opacity reasoning, the texture-unit and MaxUV traps, and the
"What to check first in Arena" list. All of it applies here unchanged.

## Research findings (short form; sources in ChaserBlend/CLAUDE.md)

- An `FF_MIXER` with `SetMinInputs(2)` is listed in Resolume's **Blend Mode**
  dropdown, on layers and on effects, and not in the effects browser. Measured
  on Arena 7.27.1 Windows and 7.29 macOS by the stoatworks genlock/pepper
  mixers. It loads from `Extra Effects`.
- `inputTextures[0]` = **Dest = dry**: the layer below, or (inferred) the
  effect's input. `inputTextures[1]` = **Src = wet**: this layer, or the
  effect's result. Each has its own padding and MaxUV.
- **Arena hides a mixer's parameter 0.** A parameter **named `Opacity`** is
  bound to the opacity fader. The rest show under the Blend Mode dropdown, in
  order.
- Hybrid Constructs: Random is "also available as a blend". Its blends "need
  their opacity set to 50%".

## What it does

`out = mix( dry, wet, gate × strength )` inside slices, `out = dry` outside,
with `strength = clamp( 2 × Opacity, 0, 1 )`. `gate` is exactly Random's.
Auto reshuffles every Speed interval; Manual reshuffles once per Next, and
each selection fades on its own. Selections are capped at Max Slices and at
half the visible slices. There are Echoes, Sustain/Release and Envelope.

**View** narrows the wall exactly as in Random: slices outside the view are out
of the shuffle *and* out of the hit test, so they show the dry input. A view
matching no slice gives dry everywhere, because one never-hit column is
uploaded. That is Random's "draws nothing", which for a blend means "the
effect is not applied anywhere". With no slices loaded at all ("All"), the wet
input is everywhere, mirroring Random's pass-through.

## Parameters

`0 Opacity` (hidden by Arena, driven by the fader, default 1), then Random's
panel in Random's order minus Scaling: `1 Project, 2 View, 3 Max Slices,
4 Mode, 5 Next, 6 Speed, 7 Echoes, 8 Sustain, 9 Release, 10 Envelope`. Max
Slices (1..32) and Echoes (0..8) speak real units (`AddRangedParam`).

**ID `P6RB`, name `P6 Random Blend` (15 chars). Never change either.** The
list is append-only from now on. Scaling is dropped for the reason given in
ChaserBlend/CLAUDE.md → "Why no Scaling".

## Copies (kept in step by hand)

- `src/RandomBlendPlugin.cpp` is `../Random/src/RandomPlugin.cpp` (pre-Fill
  snapshot) with the blend changes only. `SelectionGates`, `HitGate`, the
  shuffle, View and the Project/View/Envelope reloads are unchanged.
- The parsers are byte-identical to `../Chaser/src/`, which is the same rule
  Random follows. tinyxml2 is two plain files. `shaders/random_blend.frag` is
  a verbatim copy of `../ChaserBlend/shaders/chaser_blend.frag`, with only the
  first two comment lines changed.
- Logging follows the root `CLAUDE.md` → "Fallbacks are loud": `RandomBlend:
  sequence file PARSE FAILED`, `RandomBlend: screensetup PARSE FAILED`, `RandomBlend: preset
  '<name>' … not found (or not valid XML) in …` (re-checked once a second
  until it appears), and
  `InitGL` logs the shader byte counts first (added 2026-12-13, as ChaserBlend
  already did).
- **Every slice hidden** (`All` only; an empty custom view already had this, `drawNothing` covers both) uploads one never-hit column with
  `SliceCount 1`, so every pixel is "outside every slice" = dry, exactly like
  hiding the slices one by one. Before 2026-12-13 it fell into the shader's
  "nothing loaded" case (wet everywhere, a plain crossfade). Logged once per
  transition and reported as `allHidden: 1` in the status file.

## Verified without Resolume (`scratchpad/phaseD4/`, fake HOME)

These use offscreen renders of the real class with two padded inputs of
different sizes. In Manual mode a frame is drawn right after one Next, with
Sustain = Release = 1. The checker measures every slice's gate from the
pixels. Three separate presses each lit between 1 and 3 slices at gate 1.000
and left the rest at 0. Pixels outside the slices stayed dry, and a nested
Outer lit without Inner left Inner dry. With View "Top" (3 slices, so
`totalSlots/2` caps it at 1), exactly one of TL, TM or EdgeTR was lit and
nothing outside the view. A view matching nothing gave dry everywhere. Idle
Manual (no Next) gave dry everywhere. No slices gave wet everywhere.
`ptest/run.sh`: parameter 0 is Opacity, the panel is exactly Random's minus
Scaling, and real units round-trip. The bundle reports `FF_MIXER`, `P6RB`,
inputs 2..2. Not loaded in Arena yet.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/RandomBlend-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Same fields as `../Random/`: project, view, mode, envelope, stepIndex (= running count of selections made), selected (newest live selection's size, 0 = dark), slices, geometryFile.

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic; locale-free numbers; never
throws) and the verification: `../Chaser/CLAUDE.md` → "Monitor status files".
`src/StatusWriter.h` is a byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; until then this bundle was built at `-O0`. See
`../Chaser/CLAUDE.md` → "Builds are Release by default".

