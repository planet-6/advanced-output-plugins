# ChaserBlend — Chaser as a Resolume BLEND MODE (FFGL mixer, macOS)

Standalone CMake project, like every plugin here (own `project()`, own
`build/`, own `install_dev`, own copies of everything). Siblings built the same
way and at the same time: `../BumperBlend/`, `../RandomBlend/`, `../MaskBlend/`.

## Research first: how Resolume uses an FFGL plugin as a blend mode

Done before building. Every point below was checked against a source; the ones
that are inference are marked as such.

| Finding | Source |
|---|---|
| A blend mode is an **`FF_MIXER`** (8th argument of `CFFGLPluginInfo`) with **`SetMinInputs(2)` / `SetMaxInputs(2)`**. Type and input count are separate declarations. | SDK `vendor/ffgl/source/plugins/Add/Add.cpp` (an `FF_MIXER`, "Looks like 50Add mixer"); `vendor/ffgl/source/lib/ffglquickstart/FFGLMixer.cpp` (`SetMinInputs(2)`) |
| With MinInputs 2 the plugin appears **in the Blend Mode list and not in the effects list**. | Resolume staff, forum "FreeframeGL ShaderLoader" (resolume.com/forum/viewtopic.php?t=11681&start=30, search snippet; the forum 403s automated fetches) |
| Arena registers a mixer in category 2 (same as Add, Alpha, Luma Key, Wipe …) and lists it in **every layer's Blend Mode dropdown** — and, as a side effect, in the transition list. Measured on Arena 7.27.1 (Windows) and 7.29 (macOS, M4 Max) via the REST API and the plugin's own log. | github.com/stoatworks-labs/genlock `AGENTS.md` → "What Resolume does with a mixer"; github.com/stoatworks-labs/pepper `docs/USER-GUIDE.md` |
| Mixers load from the same **`Extra Effects`** folder as effects; there is no "Extra Mixers". | pepper `docs/USER-GUIDE.md` |
| **`inputTextures[0]` = Dest = the layer BELOW** (the composite so far), **`inputTextures[1]` = Src = THIS layer** (the one whose Blend Mode is the plugin). The SDK names them `textureDest` / `textureSrc`. | genlock/pepper (measured), FFGL wiki "3. Get to know the framework better" (Mixer section), SDK `Add.cpp` |
| The two inputs arrive **padded** (measured `1280x720 of 1280x768`) and can differ in size: each needs its **own MaxUV**, applied once per fetch. | genlock `AGENTS.md` |
| **Arena hides a mixer's FIRST parameter** (index 0) entirely — stuck at its default, absent from the panel and the REST JSON. Measured on several mixers, Windows and macOS. | genlock, pepper |
| A mixer parameter **named `Opacity` is bound to the layer's opacity fader**; writing the mixer's own Opacity through the API never reached the plugin. The SDK's Add says the same: "Resolume will look for a param named "Opacity" for mix value". | genlock (log: 1 → 0.42 → 1 following the fader), SDK `Add.cpp` |
| All other parameters **do** appear, in declaration order, in the blend's panel under the Blend Mode dropdown. | genlock (25 of 26 exposed, the missing one being id 0); Hybrid Constructs screenshot caption "Colorize effect with its Blend Mode set to Chaser, showing the Chaser parameters" |
| Effects have their own Blend Mode and Opacity too ("In Arena & Avenue, blend modes are used to blend layers and effects"). | resolume.com/support/en/blend-modes |
| Resolume's own blend modes put the **pure blend at 50%**: "at 50%, the layer is added to the input. At 0%, only the input is shown; at 100% only the output". | Resolume forum (viewtopic.php?p=56219 / p=56203, search snippets) |
| The commercial product: set an effect's Blend Mode (e.g. Colorize's) to Chaser and "instead of chasing or bumping the opacity of the content, you now chase or bump the result of the applied effect. On each step, you will see the content turn red, before fading out back to the original image". And: "Resolume is a little weird in how it works with blends, so you will need to set the effect Opacity to 50% to get the best result." | hybridconstructs.com/support/chaser/plugins, saved in `scratchpad/hc_research/txt/plugins.txt` |

**Inferred, not measured:** on an *effect's* Blend Mode, Dest is the effect's
input (dry) and Src the effect's result (wet), and `Opacity` follows the
effect's own opacity fader. That is the layer measurement carried over, and it
is the only reading under which Hybrid Constructs' "turn red, then fade back to
the original image" works. Nobody has captured a frame of either from inside
Arena — see "What to check first in Arena".

## What it does

`out = mix( dry, wet, gate × strength )` inside each slice, `out = dry`
outside every slice, where:

- **dry** = `inputTextures[0]` (Dest): the layer below, or the effect's input.
- **wet** = `inputTextures[1]` (Src): this layer, or the effect's result.
- **gate** = exactly Chaser's per-slice gate for the current Step: Pattern /
  Sequence, Echoes hold, Sustain/Release or the selected Envelope, look-back
  capped at the sequence length, hidden slices dropped, smallest quad first.
- **strength** = `clamp( 2 × Opacity, 0, 1 )` (see "Opacity").

So on a Colorize set to red with Blend Mode = P6 Chaser Blend, each step's
slices turn red and fade back to the untouched picture, and everything outside
the wall is never touched. On a layer, the layer is chased in over the
composite below instead of over black.

Both inputs are premultiplied, and a linear mix of two premultiplied colours is
a valid premultiplied colour, so there is no un/re-premultiply.

**Fallbacks** mirror Chaser's: no slices loaded at all → gate 1 everywhere, i.e.
the wet input everywhere (Chaser passes the clip through rather than blacking
the wall; the blend equivalent is "behave like a plain crossfade by the fader"
rather than "silently do nothing"). No sequence chosen ("All Slices") → every
slice is lit: wet inside the wall, dry outside.

## Parameters

| # | Name | Notes |
|---|---|---|
| 0 | **Opacity** | Hidden by Arena (index 0), driven by the fader through its name. `FF_TYPE_STANDARD`, 0..1, default 1. |
| 1 | Project | as Chaser |
| 2 | Pattern | as Chaser |
| 3 | Sequence | as Chaser |
| 4 | Step | as Chaser |
| 5 | Echoes | as Chaser: slider 0–8, real units (`AddRangedParam`) |
| 6 | Sustain | as Chaser |
| 7 | Release | as Chaser |
| 8 | Envelope | as Chaser |

The visible panel is Chaser's, in Chaser's order, minus Scaling.

Opacity sits at index 0 on purpose: under either reading of Arena's behaviour
(the hidden index 0 is the mix value, or the parameter named Opacity is) it is
hidden from the panel and driven by the fader. A control the user needs must
never go at index 0 of a mixer.

**ID `P6CB`, name `P6 Chaser Blend` (15 of 16 chars). Never change either.**
This is a new plugin, so no saved composition depends on its indices yet. From
now on the parameter list is **append-only**.

### Opacity: why doubled and clamped

`strength = clamp( 2 × Opacity, 0, 1 )`: 50% and 100% both give the full blend,
and below 50% it fades linearly to the bare dry input. The reasons:

- 50% is what the commercial docs tell the user to set, and where Resolume's
  own blend modes show their pure blend.
- 100% is every layer's and effect's default. A blend that did nothing at the
  default would read as broken.
- Resolume's own 50–100% behaviour ("fade on to the pure top layer") is
  deliberately not copied. The pure wet input is what Blend Mode *Alpha*
  already gives, and copying it would make the default 100% show no chase at
  all, which is the trap the commercial product documents.

It is robust to every way Arena might treat this parameter. Driven by the
fader, the user gets the curve above. Never driven, the default 1 plays the
full chase. If Arena did its own 50–100% crossfade on top, 50% would still be
exactly right. `BlendStrength()` is one line, so changing it once Arena's real
behaviour is seen is trivial.

### Why no Scaling

Chaser's Scaling (Mask/Fill/Stretch) decides where the clip is placed relative
to each slice. A blend places nothing: both inputs are already
composition-space pictures that line up with the wall, and its only job is to
choose between them per slice. Fill on the wet input alone would chase a
resized copy of the effect result over the un-resized original, so the two
would no longer register inside the slice. That is a different effect, and
Chaser itself with Fill on the layer already does it. So the parameter is
dropped, not hidden. In a new plugin there is no saved slot to keep.

*Context at the time of writing:* the effect versions were gaining real
Fill/Stretch in a concurrent session, while this copy was taken from the
pre-Fill code. If Scaling is ever wanted here, add it **at the end** (append
only) and make it apply to the wet fetch only. Decide that with the user
first.

## Implementation notes (the traps)

- **Texture units:** dry on 0, wet on 1, the `SliceData` texture on **2** (it
  is on unit 1 in Chaser). The SDK's scoped bindings clear to 0 on exit rather
  than restoring, so they are declared interleaved (activate 0, bind 0,
  activate 1, bind 1), in their own block, and unit 2 is unbound by hand after
  that block has exited. The harness asserts units 0–2 unbound and unit 0
  active after every frame.
- **Each input has its own MaxUV** (`MaxUVDest`, `MaxUVSrc`), applied in the
  fragment shader. The vertex shader passes `uv` through unscaled. Folding one
  MaxUV into the varying (the SDK quickstart's `FFGLMixer` vertex shader does
  exactly that) reads the other input at the wrong place whenever the
  paddings differ. The negative control catches it.
- **The Y flip is kept** (`vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx`), and it
  only applies to the slice test. Both inputs are fetched at `uv`, exactly as
  Resolume hands them over. See the root `CLAUDE.md`.
- **`CanvasSizePx` is `currentViewport`.** For a layer blend that is the
  composition size (genlock measured `InitGL` at the composition's 1280×720).
  On a clip-level effect it is whatever Chaser itself sees there, which is the
  same caveat Chaser has.
- **Fewer than two inputs, or a null one → `FF_FAIL`**, never a crash.
  genlock never observed Arena sending one input, so this is a guard only.
- Every Chaser rule still holds and is copied as-is: never `FF_FAIL` from a
  setter; both files loaded in the constructor *and* at the top of
  `ProcessOpenGL`; Project reloads inside its setter; dropdowns pinned by name;
  a placeholder-only list never overwrites a remembered selection; slice data
  in a texture, never uniform arrays; 1024-slice cap logged.
- The first-render log line prints both inputs' sizes **and the Opacity the
  host sent**. It is the cheapest way to learn what Arena does with a blend's
  Opacity.
- Fallbacks are logged apart from a valid empty result (root `CLAUDE.md` →
  "Fallbacks are loud"): `ChaserBlend: sequence file PARSE FAILED`,
  `ChaserBlend: screensetup PARSE FAILED`, `ChaserBlend: preset '<name>' … not
  found (or not valid XML) in …` (re-checked once a second until it appears).
- **Every slice hidden** uploads one never-hit column with `SliceCount 1`, so
  every pixel is "outside every slice" = dry, exactly like hiding the slices
  one by one. Before 2026-12-13 it fell into the shader's "nothing loaded"
  case (wet everywhere, a plain crossfade). Logged once per transition and
  reported as `allHidden: 1` in the status file.

## Copies (kept in step by hand)

- `src/ScreenSetupParser.{h,cpp}`, `src/SequenceFileParser.{h,cpp}`:
  byte-identical to `../Chaser/src/` at the time of writing.
- `vendor/tinyxml2/tinyxml2.{h,cpp}`: two plain files, as in Outliner, Tiler
  and Wiper (not a submodule).
- `src/ChaserBlendPlugin.cpp`: `../Chaser/src/ChaserPlugin.cpp` (pre-Fill
  snapshot) with only these changes: parameter table, plugin info, two inputs,
  `BlendStrength()`, the draw block and the log prefix. The gate code
  (`HitGate`, `SliceGateAtStep`, `RebuildStepSets`, the reloads and dropdowns)
  is unchanged. A fix to Chaser's gate logic needs applying here too.
- `shaders/chaser_blend.frag`: Chaser's hit test with two inputs.
  `../BumperBlend/` and `../RandomBlend/` carry verbatim copies, with only the
  first two comment lines changed.

## Verified without Resolume

All of it is in `scratchpad/phaseD4/` and was run against a fake `HOME`.
Nothing was ever written to `~/Documents/Resolume Arena`.

- `render/render.cpp` + `render/run_all.sh`: the **real** plugin class
  renders offscreen (CGL 4.1 core and an FBO). Dry is a gradient, 1920×1080
  inside a 2048×1088 texture. Wet is a different gradient, 960×540 inside a
  1024×576 texture. Both are padded with magenta and their MaxUVs differ on
  both axes. The wall in `render/mkwall.py` is not vertically symmetric and
  has a rotated slice, a nested pair and a slice in the top-right corner.
  `render/check.py` recomputes every sample from the **spec**, not from the
  plugin's code, on a 12 px grid with a tolerance of 3/255. Results: Step 0.1,
  0.5 and 0.7 (gates 0.833, 0.5, 1); Opacity 0.25, 0.5 and 0; Echoes 1; an
  Envelope; All Slices; and no slices at all. Worst error 0.5/255 everywhere.
  Opacity 0.5 renders **byte-identical** to 1.
- **Negative controls** (`render/mutation_out.txt`). These shader mutations
  must and do fail: no Y flip (920 samples off), wet fetched with dry's MaxUV
  (608 off), dry and wet swapped, Strength ignored. Checking a correct render
  against the wrong gates fails too.
- `ptest/run.sh` (an adapted copy of `scratchpad/ptest/ptest.cpp`): every
  `FF_TYPE_STANDARD` parameter survives the host echoing real units back. It
  also checks that parameter 0 is `Opacity` (standard, 0..1, default 1), that
  there is no Scaling, and that the panel after Opacity is exactly Chaser's.
  `ptest/probe` loads the built bundle through `plugMain` and reports
  `FF_MIXER`, `P6CB`, `P6 Chaser Blend`, inputs 2..2.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/ChaserBlend-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Same fields as `../Chaser/`: project, sequence, pattern, envelope, step, stepIndex, stepCount (0/0 with no sequence), slices, geometryFile.

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic; locale-free numbers; never
throws) and the verification: `../Chaser/CLAUDE.md` → "Monitor status files".
`src/StatusWriter.h` is a byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; until then this bundle was built at `-O0`. See
`../Chaser/CLAUDE.md` → "Builds are Release by default".

## What to check first in Arena

None of this has been loaded in Arena yet.

1. **Where it appears.** It should be in the Blend Mode dropdown of a layer and
   of an effect, and *not* in the effects browser, after Preferences → rescan
   or a restart.
2. **The panel** should be Project … Envelope, with no Opacity row.
3. **Which input is which on an effect.** Use Colorize (red) with Blend Mode =
   P6 Chaser Blend and Step animated. Lit slices should go red and fade back,
   and the wall outside the slices should stay the original. If it is the
   other way round (red everywhere, the original only in lit slices), Arena
   swaps Dest and Src for effect blends, and the fix is swapping the two
   `inputTextures` indices.
4. **Opacity.** Compare effect Opacity 100% with 50%. Both should look the
   same. Read `ChaserBlend: first render … opacity X` in
   `~/Library/Logs/Resolume Arena/Resolume Arena log.txt` to see what Arena
   actually sent.
5. After any shader edit, re-select the blend mode or restart Arena. Shaders
   load from disk at `InitGL` only.
