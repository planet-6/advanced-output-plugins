# BumperBlend — Bumper as a Resolume BLEND MODE (FFGL mixer, macOS)

Standalone CMake project, same rules as every plugin here. Built together with
`../ChaserBlend/`, `../RandomBlend/` and `../MaskBlend/`. **Read
`../ChaserBlend/CLAUDE.md` first.** It has the full research table with
sources, the Opacity reasoning, the texture-unit and MaxUV traps, and the
"What to check first in Arena" list. All of it applies here unchanged.

## Research findings (short form; sources in ChaserBlend/CLAUDE.md)

- An `FF_MIXER` with `SetMinInputs(2)` is listed in Resolume's **Blend Mode**
  dropdown, on layers and on effects, and not in the effects browser. Measured
  on Arena 7.27.1 Windows and 7.29 macOS by the stoatworks genlock/pepper
  mixers. It loads from the same `Extra Effects` folder.
- `inputTextures[0]` = **Dest = dry**: the layer below, or (inferred) the
  effect's input. `inputTextures[1]` = **Src = wet**: this layer, or the
  effect's result. They are padded and can differ in size, so each gets its
  own MaxUV.
- **Arena hides a mixer's parameter 0.** A parameter **named `Opacity`** is
  bound to the opacity fader. Every other parameter shows under the Blend
  Mode dropdown, in order.
- Hybrid Constructs: Bumper "also comes as a blend". You "bump the result of
  the applied effect" and "need to set the effect Opacity to 50%".

## What it does

`out = mix( dry, wet, gate × strength )` inside slices, `out = dry` outside,
with `strength = clamp( 2 × Opacity, 0, 1 )`, so 50% and 100% are both the full
blend. `gate` is exactly Bumper's: Next and Previous taps, Blast, Auto Reset,
the Fade Speed duration, the Echoes hold in seconds, Sustain/Release or an
Envelope. Each tap bumps the effect's result in on that step's slices, and it
fades back to the untouched picture. As in Bumper, with a sequence chosen
nothing is lit until the first Next. With "All Slices", every slice is wet.
With no slices loaded, the wet input is everywhere.

## Parameters

`0 Opacity` (hidden by Arena, driven by the fader, default 1), then Bumper's
panel in Bumper's order minus Scaling: `1 Project, 2 Pattern, 3 Sequence,
4 Next, 5 Previous, 6 Blast, 7 Blast Speed, 8 Auto Reset, 9 Reset Delay,
10 Fade Speed, 11 Echoes, 12 Sustain, 13 Release, 14 Envelope`.

**ID `P6BB`, name `P6 Bumper Blend` (15 chars). Never change either.** The
list is append-only from now on. Scaling is dropped for the reason given in
ChaserBlend/CLAUDE.md → "Why no Scaling".

## Copies (kept in step by hand)

- `src/BumperBlendPlugin.cpp` is `../Bumper/src/BumperPlugin.cpp` (pre-Fill
  snapshot) with the blend changes only. It **includes Bumper's later
  hit-history fix**, ported verbatim after the snapshot was taken: the history
  is pruned by age with a `kHistoryCap` of 4096 as a backstop, and the
  per-slice walk is deduplicated to the newest entry per step. A future fix to
  Bumper's transport or gate needs the same treatment here.
- The parsers are byte-identical to `../Chaser/src/`. tinyxml2 is two plain
  files. `shaders/bumper_blend.frag` is a verbatim copy of
  `../ChaserBlend/shaders/chaser_blend.frag`, with only the first two comment
  lines changed.
- Logging follows the root `CLAUDE.md` → "Fallbacks are loud": `BumperBlend:
  sequence file PARSE FAILED`, `BumperBlend: screensetup PARSE FAILED`, `BumperBlend: preset
  '<name>' … not found (or not valid XML) in …` (re-checked once a second
  until it appears), and
  `InitGL` logs the shader byte counts first (added 2026-12-13, as ChaserBlend
  already did).
- **Every slice hidden** uploads one never-hit column with
  `SliceCount 1`, so every pixel is "outside every slice" = dry, exactly like
  hiding the slices one by one. Before 2026-12-13 it fell into the shader's
  "nothing loaded" case (wet everywhere, a plain crossfade). Logged once per
  transition and reported as `allHidden: 1` in the status file.

## Verified without Resolume (`scratchpad/phaseD4/`, fake HOME)

Offscreen renders of the real class over the asymmetric wall, with two padded
inputs of different sizes:

- idle (nothing lit, all dry);
- Next → step 1 lit;
- Next, Next → steps 1 and 2 both lit, the most recent hit winning per slice;
- Previous → step 2 lit (−1 wraps);
- Opacity 0.3 → strength 0.6;
- no slices → wet everywhere.

Worst error 0.45/255 across all of them. The renders run with Fade Speed 1
(0.1 s) and Sustain = Release = 1, so that a frame drawn milliseconds after a
tap is deterministically at gate 1. `ptest/run.sh`: parameter 0 is Opacity,
the panel is exactly Bumper's minus Scaling, and real units round-trip. The
bundle reports `FF_MIXER`, `P6BB`, inputs 2..2. Not loaded in Arena yet.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/BumperBlend-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Same fields as `../Bumper/`: project, sequence, pattern, envelope, stepIndex (transport step, wrapped), stepCount, slices, geometryFile; no `step`.

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic; locale-free numbers; never
throws) and the verification: `../Chaser/CLAUDE.md` → "Monitor status files".
`src/StatusWriter.h` is a byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; until then this bundle was built at `-O0`. See
`../Chaser/CLAUDE.md` → "Builds are Release by default".

