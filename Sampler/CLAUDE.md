# Sampler — native FFGL plugin for Resolume Arena (macOS)

Fills every Advanced Output slice with **one colour sampled from the input
video underneath that slice** (or, in Blend, a gradient between the colours at
its four corners). The wall turns into flat colour patches that follow the
picture — the look of an LED wall that "glows with" the main screen without
showing the image itself.

Sibling of `../Chaser/`, built in Phase C: same "read the ScreenSetup XML from
disk, one instance covers the whole wall, mtime-gated live reload" foundation.
**Read `../Chaser/CLAUDE.md` first** for that foundation; this file only
covers what's different. Plugin ID **`P6SM`** (the `P6` prefix keeps clear of
any ID the commercial product uses), display name **`Planet 6 Sampler`** —
exactly the 16 characters FFGL's `PluginInfoStruct` allows. Never change the
ID: Resolume stores it in every saved composition.

## Parameters (panel order = index)

| # | name | type | notes |
|---|---|---|---|
| 0 | Project | option | hidden and ignored since 2026-12-08 (root `CLAUDE.md`) |
| 1 | View | option | `All` + the editor's views, as in Random |
| 2 | Sample Mode | option | `Center` / `Average` / `Blend`, default **Average** |
| 3 | Color Mode | option | `Color` / `Luminance` |
| 4 | Show Original | boolean | off = transparent black outside the slices |

No sequence, no Step, no Envelope: **every slice in the view is lit, always.**
Gating Sampler by a sequence is what putting Chaser after it in the same layer
already does, so it was not duplicated here.

## Sampling happens in the shader, per fragment

The four corners are already in the `SliceData` texture (rows: v0/v1, v2/v3,
bounding box), so each fragment that lands in a slice fetches the input at
that slice's centre and/or corners directly. The alternative — read the frame
back to the CPU, compute one colour per slice, upload — would stall the GPU
pipeline every frame (`glReadPixels` waits for the frame to finish), which is
exactly the cost an effect must not have in Resolume. The per-fragment cost is
1 fetch (Center) or 5 (Average/Blend), always at the same few points per
slice, so they are texture-cache hits.

- **Center** — one sample at `(v0+v1+v2+v3)/4`, which is the bilinear
  `(0.5, 0.5)` of the quad and, for any rotated rectangle (a parallelogram),
  its geometric centre.
- **Average** — centre + 4 corners, equal weights. Default because a single
  pixel flickers with every bit of detail or noise that crosses it; five
  points spread over the slice are a much steadier "colour of that area".
  On a *linear* gradient Average equals Center exactly (the corners of a
  parallelogram average to its centre) — that is correct, not a bug; use a
  non-linear input (quadrants) to tell them apart.
- **Blend** — the four corner samples bilinearly across the slice in the
  quad's **own** `(u,v)`, obtained with `InvBilinear()`. So a rotated slice
  gets a gradient rotated with it, running corner to corner of the slice and
  not along the screen axes. On a linear input gradient Blend reproduces the
  input inside every slice to within 1/255 — which is the cheapest
  correctness check there is.

### `InvBilinear` is copied from Tiler, verbatim

Tiler carries the original inverse-bilinear solve (now copied into six shaders); `sampler.frag` has a
verbatim copy of the function body (not shared — the root `CLAUDE.md`'s
independence rule). Its two traps travel with it: the `u` divisor is chosen by
the **larger** component of `den` (a fixed `den.x` divides by zero for a slice
rotated near 90°), and `k2 ≈ 0` is the parallelogram case — the *common* case
for a rotated `InputRect` — where the quadratic degenerates. See
`../Tiler/CLAUDE.md` → "The one genuinely new piece of maths".

**No winding normalisation is needed here**, unlike Tiler/Outliner. Reversing
`v0→v1→v2→v3` swaps the roles of `u` and `v` in `InvBilinear`, but Blend
assigns each colour to its **vertex**, not to an axis, and bilinear
interpolation of four vertex values is the same surface whichever axis is
called `u`. Verified, not argued: the rotated slice written with reversed
winding renders **byte-identical** in all three modes on both test inputs.
Tiler needs the normalisation because Mirror X/Y and the grid's aspect *are*
axis-dependent; if Sampler ever gains an axis-dependent control, it will need
it too.

## Traps

- **The Y flip has to be undone when sampling.** `pixelPos` is built top-left
  (`vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx`, the repo-wide rule), so turning
  a composition point back into a texture coordinate must flip again:
  `vec2( n.x, 1.0 - n.y ) * MaxUV` in `SampleAt()`. This is a **second** place
  the mirror can live, independent of the hit test: with the hit test right
  and `SampleAt` unflipped, every slice is in the right place and wears the
  colour of the slice mirrored about the horizontal centre line. The render
  check catches it (a mutant with `n * MaxUV` turns the top-left slice blue
  instead of red) — rebuild that check before touching `SampleAt`.
- **Corners are sampled 1.5 px inside the slice**, along the diagonal toward
  the centre (`CornerPoint()`; capped at a quarter of the diagonal for tiny
  slices). Exactly on the vertex, `GL_LINEAR` blends in the texels just
  *outside* the slice — the neighbouring slice's picture — so a corner of a
  slice next to a bright one would pick up its colour. 1.5 px along the
  diagonal is just over one texel in each axis, which takes the filter's
  footprint fully inside.
- **Average and Blend work on premultiplied colour**, which is the correct
  way round: a transparent corner contributes nothing instead of pulling the
  result toward black. Luminance is Rec. 709 luma of the premultiplied
  colour — linear in rgb, so it is `luma × alpha` and stays premultiplied.
- **`MaxUV`** scales every sample, not just the passthrough: the input can be
  a texture whose hardware size is bigger than its content.

## View, hidden slices and the empty view

Exactly Random's rules (`../Chaser/CLAUDE.md` → "View"): `All` = every slice
minus `hiddenSlices`; a custom view **replaces** that filter; slices outside
are out of the hit test too. Pinned by name, placeholder-only lists never
overwrite the remembered view, and the Project setter reloads the file inside
the setter so a restored composition resolves View against the right project.

**An empty or unmatched view draws no slice** — one column with an inside-out
bounding box (min > max) is uploaded with `SliceCount 1`, which every pixel
rejects, so every pixel takes the "outside every slice" path and Show Original
still decides what is there. Without it `SliceCount 0` would trigger the
shader's "nothing loaded" passthrough and flash the clip onto the wall. `All`
with no slices loaded keeps the passthrough (the right failure mode for "no
screen setup"). Same trick as Outliner/Tiler.

**`All` with every slice hidden** takes the same path (since 2026-12-13;
before, only a custom view did, and hide-all fell into the "nothing loaded"
passthrough and showed the whole clip). It now looks exactly like hiding the
slices one by one: no slice drawn, Show Original decides. Logged once per
transition (`Sampler: all N loaded slices are hidden …`) and reported as
`allHidden: 1` in the status file; `drawNothing` covers both cases.

The sequence file is otherwise ignored: sequences and envelopes are parsed
(the parser is the verbatim shared copy) and dropped. A missing sequence file
is normal for Sampler and is not logged as a problem.

## Shared-shaped code (deliberate verbatim copies)

`src/ScreenSetupParser.{h,cpp}` and `src/SequenceFileParser.{h,cpp}` are
**byte-identical** to Chaser's — take Chaser's copy verbatim rather than
editing these (check with `md5` across every copy — 11 at the last count). `PointInQuad` is
chaser.frag's, `InvBilinear` is tiler.frag's. tinyxml2 is **two plain files**
in `vendor/tinyxml2/`, like Outliner/Tiler, not a submodule — same reasoning
(see `../Outliner/CLAUDE.md`). Nothing is shared via a library.

Slices upload **smallest-quad-first** (first-match-wins hit test, so a slice
nested in a bigger one shows its own colour) and up to **1024** of them, the
same cap as the siblings since Phase C; more are dropped in file order and
logged once.

## Performance

CPU per frame is negligible (≈0.1 ms at 1024 slices). The GPU cost is the hit
test, linear in the slice count: ≈1.5 ms at 80 slices and ≈12.7 ms at 1024
slices tiling a 1920×1080 composition (M3 Pro). The bounding-box reject makes
it cheaper than Chaser's loop (≈19 ms at 1024) but it is still the limit on a
very large wall — see `../Chaser/CLAUDE.md` → "1024 slices" for the spatial
grid that would fix it for every plugin.

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target Sampler
cmake --build build --target install_dev
```

Shaders are read from disk only in `InitGL`: after a shader edit **remove and
re-add the effect** (or restart Resolume). The screen setup and the sequence
file reload live.

The log tells every fallback apart from a valid empty result (root
`CLAUDE.md` → "Fallbacks are loud"): `Sampler: sequence file PARSE FAILED`
(a *missing* file is still silent, it is normal here), `Sampler: screensetup
PARSE FAILED` and `Sampler: preset '<name>' … not found in …` (re-checked once
a second until it appears). `InitGL` logs the shader byte counts first (added
2026-12-13; it was the one log the siblings had and Sampler did not).

## Verifying without Resolume

Verified before the user ever loaded it, by driving the **real plugin class**
(constructor → setters by name → `InitGL` → `ProcessOpenGL` into an FBO)
against a fake `$HOME`, with the input defined in composition coordinates
(top-left) and uploaded bottom row first, exactly as a GL texture of the
composition is laid out. The wall is the repo's asymmetric 9×5 grid without
its top row, plus a big slice behind rows 1–2 (nesting) and one slice rotated
30° straddling the x = 960 split. Harness: `scratchpad/phaseC1/render/`.

| check | result |
|---|---|
| every mode × {gradient, quadrants} vs an independent Python model of the shader (~56k px each) | worst error 1/255, all 38 slices seen |
| quadrants, Center: top-left slice red, bottom-left blue | yes — a Y-mirrored `SampleAt` mutant swaps them |
| Blend on a linear gradient = the input, incl. the 30° slice | worst 1/255 |
| Center fills the rotated slice with one colour = input at its centre | (133, 33, 64) both |
| Average on the slice straddling both splits | (153, 102, 102) = (2·red + green + blue + white)/5 |
| reversed winding | byte-identical, all modes |
| empty view: Show Original off / on; no slices loaded | all 0 / the input / passthrough |
| `View` with one slice | lit area = slice area exactly |

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/Sampler-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Fields: project, view, slices, geometryFile only — Sampler plays no sequence, so the step fields are omitted rather than sent as zeros.

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic; locale-free numbers; never
throws) and the verification: `../Chaser/CLAUDE.md` → "Monitor status files".
`src/StatusWriter.h` is a byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; until then this bundle was built at `-O0`. See
`../Chaser/CLAUDE.md` → "Builds are Release by default".

## Communication norms

Same as `../Chaser/CLAUDE.md` — the user writes in Slovenian, does all in-app
testing and reports back with screenshots, and what he sees is ground truth;
what he thinks caused it is a hypothesis.
