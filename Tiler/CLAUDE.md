# Tiler — native FFGL plugin for Resolume Arena (macOS)

Draws an animated grid of pixel tiles **inside** every Advanced Output slice,
optionally gated by a sequence authored in `../Chaser/SequenceEditor/`.

Built from the [Hybrid Constructs Chaser
suite](https://hybridconstructs.com/support/chaser/plugins/) documentation
("Tiler" section). Sibling of `../Chaser/` and, most directly, of
`../Outliner/`: same "read the ScreenSetup XML from disk, one instance covers
the whole wall, mtime-gated live reload" foundation, and the same
`ChaserSequences.json`. **Read `../Chaser/CLAUDE.md` first** for that shared
foundation, and `../Outliner/CLAUDE.md` for the sequence-gate-plus-animation
pattern this repeats. This file only covers what's different.

## The one genuinely new piece of maths: inverse bilinear

Every other plugin here needs only *scalars* derived from the slice: Chaser
needs "am I inside", Outliner needs a distance to the boundary and a perimeter
coordinate. Tiler needs a real **2D coordinate local to the slice**, because a
grid has to be laid over it. Nothing in this repo had one when Tiler was
built, which is why Chaser's `Scaling` Fill/Stretch stayed unimplemented until
Phase D.

`InvBilinear()` in `shaders/tiler.frag` inverts the bilinear map of the quad.
Tiler's is the **original**: it has since been copied verbatim into
`sampler.frag`, `wiper.frag`, and the `chaser.frag` / `bumper.frag` /
`random.frag` Fill/Stretch path, so a fix to it has to go into all six.
Two things in it are load-bearing and will look like over-engineering:

- **The `u` divisor is picked by the larger component of `den`.** A fixed
  `den.x` is *zero* for any slice rotated near 90°, and the user's wall really
  does contain rotated slices (`orientation="-0.72"` rad, confirmed in the
  XML). This is a division by zero on real hardware, not a theoretical one.
  Verified: a 90° rotated 800×400 slice renders exactly 80000 lit pixels at
  Tile Size 80 / Radius 0.5, the same as the axis-aligned case.
- **`k2` near zero is the parallelogram case** and the quadratic degenerates.
  A rotated `InputRect` *is* a parallelogram, so this is the common path, not
  the edge case.

### Winding is normalised before the inverse, not after

If `v0→v1→v2→v3` runs the other way, `InvBilinear` silently swaps the roles of
`u` and `v`, and every axis-dependent control (Mirror Slice X vs Y, the grid's
aspect) inverts on somebody else's screen setup. The shader computes the signed
area and, when it is negative, passes the corners as `v0, v3, v2, v1`. Same
technique as `../Outliner/`, same reason: this is the class of quiet mirroring
that already cost Chaser a full round of work.

Verified numerically rather than by eye — the same rectangle written into the
XML with reversed winding renders **byte-identical**, and so does it with
Mirror Slice X on, and with Mirror Slice Y on. Rebuild that test before
touching `InvBilinear`.

## Tile Size is in pixels, not a tile count

`Tile Size 80` means an 80×80 px tile in **composition** space, as in the real
product. A tile therefore stays square whatever shape the slice is, and a
bigger slice simply gets more tiles.

The rejected alternative was "N×N tiles per slice". It sounds tidier and is
wrong for this user: it makes tiles stretch with each slice's aspect ratio, and
he already thinks in panel pixels — the Sequence Editor's Pixelmap mode takes
Panel Size X/Y in pixels too. Confirmed with him before building.

`wPx`/`hPx` come from `length()` of the edges in the shader rather than an
uploaded fifth texture row: two `length()` calls are cheaper than the row.

### The range is 1–128 px, and the ceiling is the part that matters

It shipped as 2–256 for one round and the user asked for smaller tiles. **The
floor was never the problem** — 2 px was always reachable, and on his 768×1024
slice that is 384×512 tiles. The *slider* was the problem:

| Tile Size | on the old 2–256 slider | on the new 1–128 slider | tiles on his slice |
|---|---|---|---|
| 8 px | 2.4 % | 5.5 % | 96 × 128 |
| 20 px | 7.1 % | 15.0 % | 38 × 51 |
| 48 px | 18.1 % | 37.0 % | 16 × 21 |
| 96 px | 37.0 % | 74.8 % | 8 × 11 |

Every fine grid he actually wanted lived in the bottom tenth of the travel,
while the top 60 % produced 3–7 tiles across a slice and nothing worth looking
at. Halving the ceiling doubles the resolution across the whole control, and
128 px is still 6×8 tiles on his slice — chunkier than the reference
screenshot's own look — so nothing usable was given up at the top.

**Diagnostic rule this is the second instance of** (Outliner's `Feather` was
the first): when a control "can't reach far enough", check *what fraction of
the slider produces visible change* before touching the limit the user pointed
at. Twice now the answer has been to move the opposite end.

Note the floor moved to **1 px**, not because 1 px tiles are useful but because
there is no reason to forbid them: the per-fragment cost is O(slices) and the
tile maths is O(1), so tile count is free. "As small as it goes" now really is
per-pixel.

**The host speaks real pixels here, not 0–1.** Tile Size was once registered
as `SetParamInfo( …, Normalize( 80 ) )` + `SetParamRange`, on the belief that
Resolume sends normalised values. It doesn't (see the root `CLAUDE.md` →
"`SetParamRange` means the parameter speaks REAL units"): the user's saved
`.avc` stored `default="0.622…"` and `value="2"`, and the plugin
`Denormalize`d that displayed "2" into ~255 px tiles. It now goes through
`AddRangedParam` like every other ranged param here — the setter clamps the
real value into 1–128, the getter returns it unchanged.

It is also a **`FF_TYPE_STANDARD` slider**, not `FF_TYPE_INTEGER`: Resolume
draws an integer param as an un-draggable `-`/`+` stepper, which across 128
positions is unusable (the same reason `Echoes` is a slider). The raw float is
stored so the host gets back exactly what it set; it is rounded to whole
pixels only where it is handed to the shader.

## Mirror Slice X/Y vs Mirror Comp — different scales, different places

Both are described in one breath in the docs ("mirror every slice to bring some
symmetry into your show") and they are **not** the same control.

- **Mirror Slice X/Y** folds the *tile id* about the middle of its own slice,
  in the shader: `tileId.x = min( tileId.x, tileCount.x - 1 - tileId.x )`. It
  moves the pattern, never the geometry.
- **Mirror Comp** gives a slice and its mirror image **across the wall** the
  same pattern key, so the two halves of the wall play identically. It is
  resolved in **C++**, because it needs every slice's centroid to find each
  slice's partner — which the shader doesn't have.

Mirror Comp uses `min(i, partner)` rather than the partner outright so the
pairing is symmetric: both slices must land on the same key, or they still
differ. On a wall with no mirror partner the nearest match is the slice itself,
which degenerates back to the identity with no special case. The O(N²) search
only runs when the checkbox is on, and since the cap went to 1024 only when its
inputs change: `mirrorCache` keeps the exact inputs (every centre, every key,
the wall centre) and reuses the result while they compare equal. At 1024 slices
the search is ~1M `hypot()` calls, which was ~1.6 ms of CPU every frame for an
answer that only moves with the wall, the hidden list or the view.

Verified on a synthetic 9-column wall: with Mirror Comp on, 324/324 mirrored
tile pairs match; with it off, 36/324 — exactly the centre column, which is its
own partner.

## View: which slices this instance works on

`View` (the real product's name for it) is parameter **1**, right after
`Project` — the user accepted that it shifts every later index by one more (an
older composition comes back one slot out of place, as when `Project` was
added). Entry 0 is **`All`** = every slice minus the editor's `hiddenSlices`,
exactly what Tiler drew before views existed. Entries 1..N are the custom
`"views"` in the sequence file (`{name, slices}`, `slices` = visible slices).
The rules are the same as Outliner's — read `../Outliner/CLAUDE.md` → "View";
the Tiler-specific parts:

- Only the view's slices are tiled and uploaded, so only they are in the hit
  test. A view is an explicit list and is **not** filtered by `hiddenSlices`.
- **The pattern key is the slice's position in `All`** (a view-only slice gets
  one past the end of `All`, by file order), so in `All` it is the old index
  and a slice shows the same pattern in every view. **Fan Comp's centre and
  Mirror Comp's partner search are over `All` too**: a slice pairs with the
  same partner in a view that leaves the partner out. Mirror Comp's search
  starts at the slice itself and takes `min(key, partner key)`, so in `All` it
  is exactly the old `min(i, partner)`.
- An empty or unmatched view draws **nothing** (one never-hit column instead of
  `SliceCount 0`, which would pass the whole clip through).
- `"envelopes"` are parsed by the shared parser copy, not used yet.

## Matrix mode (digital rain)

The fourth `Mode` entry, **appended** (Rainbow 0 / Minimal 1 / Texture 2 /
Matrix 3), so no parameter index moved and every saved Rainbow/Minimal/Texture
instance comes back unchanged — all three are byte-identical to the
pre-Matrix build across the whole test matrix (Color Pattern/Sample, shapes,
grid, mirrors, gated, views).

It is the one mode that is not a per-tile envelope. Every tile of a **column**
shares one falling drop; a tile's brightness is how far behind the drop's head
it is. All of it is keyed on the column, so it costs a few hashes per pixel and
no loop.

- **Phase (+ Speed) drives the fall**, and one 0..1 sweep of a column's own
  `fract()` is exactly one drop: the head enters at the top row and the tail
  has fully left the bottom row before it wraps. Phase 0, 1 and 2 render
  byte-identical, at Randomise 0 and at Randomise 1.
- **Randomise is the fraction of columns knocked off the shared beat**, the
  same shape as the per-tile Randomise: at 0 every column falls in lockstep (a
  band sweeping down the slice), at 1 each column has its own offset.
  Scattered columns also fall 1 or 2 times per cycle — an **integer** rate,
  because a fractional one would jump at the loop point.
- **Seed** shuffles the column offsets; **Fan Comp** staggers whole slices by
  distance from the wall centre; **Length** is the tail as a fraction of the
  column (minimum one tile).
- **Tile Color** tints the trail; the head is mixed 65 % towards white, like a
  fresh glyph. `Color = Sample` replaces the colour with the clip but keeps the
  rain as the brightness.
- Each trail tile has a static per-tile brightness (0.55–1) so it reads as a
  column of glyphs rather than a gradient. **Static on purpose**: a variation
  that changed once per drop would change when the host loops Phase, which is
  a visible jump. This also means Seed matters at Randomise 0, like Minimal.
- "Down" is the slice's own v axis (v0 → v3), so on a rotated slice the rain
  falls along the slice. Mirror Slice Y folds the rows, so it then falls from
  both ends into the middle.
- Shape / Radius / Softness / Edge Only / Grid apply exactly as in the other
  modes — Matrix only replaces the per-tile `life` and the colour.

**The row count is `tileCount.y`, which carries a tolerance.** First version:
the head ran exactly one row late on an axis-aligned 520×380 slice at Tile
Size 20. Cause: GPU `length()` returns 380 as a hair over 380, so `ceil(380/20)`
is **20**, and the drop spent part of every cycle falling through a phantom row
0 px tall. Matrix got its own `ceil(hPx/tsz - 0.01)` first; since the Edge Only
fix below, the shared `tileCount` uses that same formula and Matrix just reads
`tileCount.y` (same expression, so Matrix renders byte-identically). Found by a numeric check, not
by eye: with Randomise 0 every column must have its head at
`floor(phase × (rows + tail))`; 18/18 columns match at 8 phases.

### Fixed: Edge Only dropped an edge on exact-multiple slices

The same phantom row/column used to sit in `tileCount` for every mode, and
there it broke **Edge Only**: the "last" row was the 0 px phantom, so the real
last row was not `onEdge`, and the slice lost that whole side of its ring.
It also normalised Rainbow's diagonal by one tile too many and folded Mirror
Slice X/Y about the wrong middle. `tileCount` is now
`ceil( size / tsz - 0.01 )`, the Matrix tolerance.

**Why it only showed on exact multiples, and only on some of them.** It needs
`length()` to land a hair *above* the multiple; when it comes out exact (800
and 400 do, and 520 does at Tile 40) there is no phantom. That is why the
table's "Edge Only 41600 px" check always passed, and why the bug looked
random across tile sizes. Measured on the pre-fix build (wall `homeTE`, Mode
Minimal, Randomise 0, Radius 0.5): at Tile 20 a 520×380 slice lost its whole
bottom row (24 cells), a 500×300 its right column, a reversed-winding rotated
140×300 its right column; a 240×240 square lost its right column *and* bottom
row at every Tile Size from 20 to 80, and at Tile 30 a 90×600 lost both too.
(The older note here that a 90×600 loses its right column *at Tile 20* was a
misreading: 90 is 4.5 tiles there, and dropping the half-cell last column is
the "whole cells only" rule working as designed.)

**What the fix changes, and what it doesn't.** It was held back once because
it changes output, and the decision to change it was made explicitly (Phase
D). Proven against the pre-fix build, real plugin class, same fake homes:

- **Every slice whose sides are not a multiple of Tile Size renders
  byte-identically** — 72/72 renders on a wall of only such slices (rotated,
  reversed winding, trapezoid, 1601×23 strip; Tile 20/30/40/60/80; all four
  modes, Edge Only, grid, both mirrors, Sample, gated).
- On walls with exact multiples, **every differing pixel lies inside a slice
  that is an exact multiple** (or within 1 % of a tile of one, below) — 125
  differing renders, checked pixel by pixel against first-match ownership.
  Minimal / Texture / Matrix / Sample without Edge Only or a mirror never
  differ at all; only Rainbow's hue (diagonal normalisation), Edge Only and
  the Mirror Slice fold do.
- With the fix, **every expected edge cell is lit on every slice**, axis-aligned
  and rotated, at Tile 20/30/40/60/80/128; lit pixel counts equal
  `cells × (lit block)²` exactly on the axis-aligned slices.

**The tolerance is 1 % of a tile, not "float noise only".** A side up to
1 % of a tile *past* a multiple is now counted as the multiple: its sliver
(under 1 % of a tile) falls into the last real tile through the
`tileId` clamp, and that tile becomes the edge. Matrix already read it that way.
With integer XML sizes this is reachable only at Tile Size ≥ 100 (1 px over):
a 257×129 slice at Tile 128 is 2×1 tiles now, 3×2 before, so its Rainbow hue
and mirror fold changed too (measured). Narrowing it would split the count
between Matrix and the other modes again; widening it towards the `whole`
test's 0.5 px would change ordinary non-multiples. Don't move it without
re-running the attribution check: render old and new builds, assign every
differing pixel to the slice that owns it (first match, smallest area first)
and confirm each such slice is a multiple of that render's Tile Size.

## 1024 slices, and keeping the frame cheap at that size

`kMaxSlices` is **1024** (was 256), the same cap as Chaser. `InitGL` reads
`GL_MAX_TEXTURE_SIZE` (16384 on the M3 Pro; GL 4.1 core guarantees that) and
caps to it if a driver reports less. Slices past the cap are dropped in file
order **and logged** once per distinct count, for `All` and for a custom view.

CPU per frame at 960–1024 slices (16-step sequence over half the wall,
Echoes 8, 64 hidden slices) went from 3.7 ms (All) / 5.2 ms (view) /
5.3 ms (Mirror Comp) / 6.7 ms (view + Mirror Comp) to 0.12–0.23 ms in every
case: step membership is a hash set per step (`RebuildStepSets`, Chaser's
fix), the hidden and view-name tests are hash lookups, the view's "position in
All" is an index instead of an O(N²) search, `QuadArea` is cached per reparse,
and Mirror Comp is cached as above. The GPU side is ~9 ms for a 1080p frame
fully covered by ~1000 slices — the per-pixel loop is unchanged, and a coarse
screen-space grid would be the next step if a wall that size is ever real.

## Rainbow hue is normalised by the tile count

`hue = fract( diag + Phase + off )` where `diag` is the tile's diagonal
position **divided by the slice's own tile count**, so one traverse of the
diagonal is one full hue cycle at *any* Tile Size.

The first version stepped hue by a fixed 0.07 per tile. That makes a coarse
slice show a sliver of the spectrum and a fine one wrap round several times, so
"Rainbow" meant something different every time Tile Size moved. If that fixed
step ever looks simpler, this is why it isn't.

## Randomise is a fraction of tiles, not an amplitude — and it defaults to 1

The user set Speed and Phase and reported *"kot da bi vsi kvadratki startali na
isto dobo. Ni tako da bi se rendomly prizigali in ugasali."* He was right, and
it was two separate faults.

**Fault 1 — the default.** `Randomise` shipped at 0, copying the real product's
panel. At 0 every tile shares the global phase, so animating Phase or Speed
blinks the **entire wall** on and off in unison. Measured across one cycle at
Length 0.25: the lit fraction goes 100 % → 100 % → 0 % → 0 %. Tiles doing their
own thing is the entire point of this effect; lockstep is the special case. It
now defaults to **1.0**, and lockstep is still one drag away.

**Fault 2 — the shape of the control.** It was `off = Randomise * Hash01(key)`,
an *amplitude*. That moves every tile but confines them all to a sub-range of
the cycle, so the whole slider read as "beaty, slightly less beaty" and the
middle was useless. The docs say something different: *"brings in some
variation via offsetting **some** tiles to the global phase. Controlled
chaos."* — a **fraction**, not an amplitude. Now one hash decides whether a
tile is scattered at all and a second decides by how much:

```glsl
float scattered = step( 1.0 - Randomise, Hash01( key + uvec3( 19u, 83u, 41u ) ) );
float off       = scattered * Hash01( key ) + FanComp * anim.y;
```

Lit fraction across a phase cycle, measured on the user's real wall:

| Phase | Randomise 0 | Randomise 0.5 | Randomise 1 |
|---|---|---|---|
| 0.00 | 100 % | 61 % | 21 % |
| 0.15 | 100 % | 62 % | 24 % |
| 0.30 | 0 % | 12 % | 23 % |
| 0.75 | 0 % | 10 % | 23 % |

At 0.5 half the wall pulses on the beat while the other half twinkles
independently — you can see the beat *and* the chaos at once. That is the
musically useful middle the amplitude version never had.

### Seed is inert at Randomise 0, and that is correct

At `Randomise 0` with `Fan Comp 0`, changing Seed renders **byte-identical**
output in Rainbow and Texture modes — there is no randomness to seed. Minimal
and Matrix are the exceptions: Minimal's brightness boost and Matrix's per-tile
glyph brightness read the key directly, so Seed works there at any Randomise
(Matrix's column *offsets* are still lockstep at Randomise 0).

This looked like a bug against *"Seed makes it possible to switch between a
bunch of different looks… just shuffle the deck"*, and was checked before being
accepted. It is consistent: at Randomise 0 there is only one look. With
Randomise now defaulting to 1, nobody lands in the dead zone by accident.

## Fan Comp is a wall-scale control and needs a wall to be judged

Identical situation to Outliner's `Fan`, and the warning transfers verbatim: on
a 4-slice test setup it does essentially nothing visible, and that reaction
tells you nothing about the parameter. It is the only control here that acts at
the scale of the whole wall — the phase offset grows with each slice's distance
from the wall's centre, so the animation propagates outward as a ripple.

Measured offscreen on a synthetic 9×5 wall at one instant, sampling each
slice's centre colour: **Fan Comp 0 → 1 distinct colour across all 36 slices.
Fan Comp 1 → 10 distinct colours**, in concentric rings. Judge it there, not on
the user's test setup.

## `Color: Sample` and `Mode: Texture` deliberately overlap

Both read the clip. They are not the same:

- **`Color = Sample`** takes the clip's colour at **this pixel** — sharp, the
  tiles just carve the content up.
- **`Mode = Texture`** samples once at the **tile's centre** and floods the
  whole cell — a blocky mosaic.

The real product's panel carries both and so does this one. Don't "fix" the
redundancy.

## Parameter notes

- **`Softness` defaults to 0, not the real product's 1.** A crisp tile
  immediately reads as "the effect is working"; a soft one on first load is
  indistinguishable from an accidental blur.
- **`Grid Color` alpha defaults to 0**, so `Grid Size` alone draws nothing.
  Every fresh instance arriving pre-decorated with a grid would be worse than
  one extra click. The reference screenshot has a blue grid because that is the
  user's own choice, not an out-of-the-box default.
- **The grid stays visible on unlit cells** — it is the scaffolding, and it is
  what makes the wall read as a matrix of pixels rather than floating blobs.
  It is also composited *over* the tile (`tileA *= 1.0 - gridA`) so a bright
  tile can never wash out a grid line.
- **`Seed` is quantised** to one of 1024 discrete decks before it reaches the
  shader. The docs describe it as switching between a bunch of different looks
  — "just shuffle the deck" — not as morphing between them, and a continuous
  seed fed to a hash produces noise, not looks.
- **`Edge Only` keeps the outer ring AND only whole cells.** The docs say
  "fully visible", and the last column/row is clipped whenever the slice isn't
  an exact multiple of Tile Size. Verified: an 800×400 slice at Tile Size 80 is
  a 10×5 grid whose edge ring is 26 tiles (41600 px at Radius 0.5, exact); at
  Tile Size 300 it is a 3×2 grid of which only 2 cells fit whole (45000 px,
  exact). So on a non-multiple slice the right/bottom side of the ring is
  *missing by design* (the clipped cells are the edge, and they aren't whole)
  — don't confuse that with the exact-multiple bug fixed above.
- **`Speed` is a free-running rate added to `Phase`, never a multiplier.**
  Outliner shipped it as a multiplier once and it failed both ways — nothing
  happens with Phase static, and the animation jumps at every loop point for
  non-integer values with Phase animated. See `../Outliner/CLAUDE.md` →
  "Moving the line". If it is ever removed, remove the free-run term, not the
  Phase term.
- **`Randomise` and `Fan Comp` are static spread controls, not animation
  sources.** Animating either always jumps at the loop point, because each
  offset is a different non-integer fraction of a cycle. If the user reports a
  jump, check what they are animating before touching anything else. If he
  reports the opposite — everything moving *together* — that is `Randomise`,
  see its own section above.
- **Colors are `FF_TYPE_HUE/SATURATION/BRIGHTNESS/ALPHA`, four consecutive
  params each** — the only combination Resolume renders as its native
  single-swatch picker. See `src/ColorParam.h` (copied from SliceEdge).
- **`Randomise` is a deterministic hash, not an RNG.** A saved composition must
  come back with the identical scatter. (`../Random/` has the opposite
  requirement and correctly uses `std::mt19937` — not the same case, don't
  unify them.)

## Excluded on purpose (don't re-propose)

- **`SetParamGroup`.** The real product's Tiler panel does use Pattern / Shape
  / Grid groups. This repo's convention is a flat list — groups render in
  Resolume as collapsed sections you have to click open, which the user asked
  to get rid of in Chaser. The parameter *ordering* still keeps those three
  blocks together, so the panel reads the same top to bottom.
- **A `Screensetup Path` text param.** Reads to the user as "I must fill this
  in", the opposite of automatic. `ResolveScreensetupPath()` returns the one
  standard location unconditionally.
- **Blend Mode / Opacity params.** Those come from Resolume's own layer
  controls.

## Deliberate verbatim copies

`src/ScreenSetupParser.{h,cpp}` and `src/SequenceFileParser.{h,cpp}` are copied
from `../Chaser/` (byte-identical, so a diff between them shows nothing);
`src/ColorParam.h` and `src/SharedClock.{h,cpp}` from `../SliceEdge/`; and
`shaders/tiler.vert` plus `Cross2`/`PointInQuad`/`hsv2rgb` in the fragment
shader from `../Outliner/`. No shared library — same confirmed choice as
Bumper/Random/Outliner (see `../Bumper/CLAUDE.md` for why). **A fix to the
ScreenSetup parsing now has to be applied to five copies**, not four.

**tinyxml2 is two plain committed files here**, `vendor/tinyxml2/tinyxml2.{h,cpp}`,
following `../Outliner/` rather than the submodule that `Chaser/`, `Bumper/`
and `Random/` each carry. There is **no `.gitmodules` entry for this folder**.
Don't convert it for consistency's sake — consistency across the six is exactly
what this repo trades away on purpose.

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target Tiler
cmake --build build --target install_dev
```

Same shader-reload caveat as every other plugin here: shaders are read from
disk only in `InitGL`, so **remove and re-add the effect** (or restart
Resolume) after any shader edit. XML and JSON, by contrast, live-reload within
a frame — always tell the user which of the two applies.

The log tells every fallback apart from a valid empty result (root
`CLAUDE.md` → "Fallbacks are loud"): `Tiler: sequence file PARSE FAILED`,
`Tiler: screensetup PARSE FAILED` and `Tiler: preset '<name>' … not found (or
not valid XML) in …` (re-checked once a second until it appears). `InitGL`
logs the shader byte counts first.

**`All` with every slice hidden** uploads the same never-hit column as an
empty custom view (inside-out bounding box, `SliceCount 1`; `drawNothing`
covers both), so it looks exactly like hiding the slices one by one: nothing
tiled, Show Original decides. Before 2026-12-13 only the empty view had this,
and hide-all fell into the "nothing loaded" passthrough. Logged once per
transition and reported as `allHidden: 1` in the status file.

## Verifying without Resolume

Everything claimed above was measured offscreen before the user opened Arena.
Rebuild the harness whenever geometry or a wall-scale parameter is in doubt; it
is roughly half an hour of work and settles in one pass what several rounds of
reasoning cannot.

1. **`glslcheck`** — headless `CGLCreateContext` with `kCGLOGLPVersion_GL4_Core`,
   prepend `#version 410 core`, compile both stages, `glBindAttribLocation` for
   `vPosition`/`vUV`, link, print `glGetProgramInfoLog`. This is the tool that
   catches a **link** failure, which Resolume reacts to by silently never
   calling `ProcessOpenGL` with **nothing at all** in its log. It also prints
   `GL_MAX_FRAGMENT_UNIFORM_COMPONENTS` (4096 on the M3 Pro), the limit that
   killed the uniform-array approach.
2. **`render`** — CGL + FBO, compiled against this plugin's own
   `ScreenSetupParser.cpp`, rebuilding the identical 4-row `SliceData` upload,
   `glReadPixels`, then flipping bottom-up → top-down so pixel row 0 is the
   **top** of the composition and measurements compare directly against the XML
   with no mental arithmetic. Uniforms come from environment variables so a
   sweep is a shell loop.
3. **`measure.py` / `topng.py`** — stdlib only. `measure.py` reports lit-pixel
   count, bounding box, and the runs and pitch along a scanline; `topng.py`
   writes a PNG with `zlib` + `struct` and forces alpha opaque, so a viewer
   can't hide white-on-transparent and make a correct render look empty.

**The synthetic wall must not be vertically symmetric.** A Y-flip bug is
invisible on one — that is precisely how it survived in Chaser. The wall used
here is a 9×5 grid with the **top row removed**; a mirror would move it from
y 250..1000 to y 80..830, which the bounding box catches instantly.

Checks worth re-running after any change to the shader's geometry path:

| test | expectation | why |
|---|---|---|
| 800×400 slice, Tile Size 80, Radius 0.5 | exactly 10 runs of 40 px at pitch 80; 80000 lit px | the grid lands on the slice, at the right pitch |
| same, bbox | y 320..679 | y 400..759 would be the Y mirror |
| reversed winding | byte-identical output | signed-area normalisation fires |
| 30° / 45° / 90° rotation | ~80000 lit px, 90° exact | `InvBilinear`'s divisor selection |
| Edge Only at Tile Size 80 / 300 | 41600 / 45000 lit px | the "whole cells only" rule |
| Mirror Comp on a 9-column wall | 324/324 vs 36/324 pairs | the C++ partner pairing |
| Fan Comp 0 vs 1 on a 9×5 wall | 1 vs 10 distinct slice colours | it really is wall-scale |
| `View = All` vs the pre-change build | byte-identical (also with a hidden slice, and pattern-gated) | View must not change `All` |
| a custom view vs `All` | nothing lit outside the view; every pixel inside equals `All` | stable keys, confined hit test |
| Rainbow/Minimal/Texture vs the pre-Matrix build | byte-identical | Matrix must not touch the other modes |
| Matrix, Randomise 0, 520×380 at Tile 20 | head at `floor(phase × 28.5)` in 18/18 columns | the row count tolerance |
| Matrix at Phase 0 / 1 / 2 | byte-identical (Randomise 0 and 1) | seamless loop, integer rates |
| Edge Only on exact multiples (520×380, 500×300, 240², rotated 140×300 …) at Tile 20–128 | every expected edge cell lit | the `tileCount` tolerance |
| pre-fix vs fixed build, non-multiple slices only | byte-identical | the fix touches exact multiples only |
| 1000-slice wall, all lit / even-only pattern | every slice exactly right, 0 px outside | the 1024 cap and the step sets |
| 1100-slice wall | 1024 drawn, the drop logged | truncation is never silent |

The harness's float-FBO variant (`GL_RGBA32F` + `std::isfinite` over every
component) found no NaN/Inf in Matrix at Length 0, Tile Size 1 and 128, both
mirrors, Speed 4, on rotated slices and the trapezoid.

For the View checks the harness drives the **real plugin class** (constructor →
setters by name → `InitGL` → `ProcessOpenGL` into an FBO) against a fake
`$HOME` holding the synthetic wall and a `ChaserSequences.json`, so an old and
a new build render through the identical path with no reimplemented upload.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/Tiler-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Fields: project, view, sequence, pattern, step, stepIndex, stepCount (0/0 when Sequence is `All Slices`), slices (the drawn set, i.e. the view), geometryFile. **No `envelope`** — Tiler plays none.

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic; locale-free numbers; never
throws) and the verification: `../Chaser/CLAUDE.md` → "Monitor status files".
`src/StatusWriter.h` is a byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; until then this bundle was built at `-O0`. See
`../Chaser/CLAUDE.md` → "Builds are Release by default".

## Communication norms

Same as `../Chaser/CLAUDE.md` — the user writes in Slovenian, does all in-app
testing and reports back with screenshots, and prefers researched
Resolume/FFGL specifics over guesses. What he sees is ground truth; what he
thinks caused it is a hypothesis.
