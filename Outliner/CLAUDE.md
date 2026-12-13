# Outliner — native FFGL plugin for Resolume Arena (macOS)

Strokes an outline **inside** every Advanced Output slice, optionally with
tapered lines running around each slice's perimeter, optionally gated by a
sequence authored in `../Chaser/SequenceEditor/`.

Built from the [Hybrid Constructs Chaser
suite](https://hybridconstructs.com/support/chaser/plugins/) documentation
("Outliner" section). Sibling of `../Chaser/`: same "read the ScreenSetup XML
from disk, one instance covers the whole wall, mtime-gated live reload"
foundation, and the same `ChaserSequences.json`. **Read `../Chaser/CLAUDE.md`
first** for that shared foundation; this file only covers what's different.

## Why this exists next to SliceEdge

They do a visually similar thing and are still two different plugins, on
purpose. The user's own framing: *"Slice edge ... ne gleda iz te aplikacije
ven"* — SliceEdge doesn't look out of the Sequence Editor app.

| | where the geometry comes from | instances |
|---|---|---|
| `../SliceEdge/` | ray-marches the alpha channel of a clip that Slice Transform has shaped | one per slice |
| `Outliner/` | real `InputRect` vertices out of `AdvancedOutput.xml` | one for the whole wall |

**SliceEdge is not touched by this plugin and must not be.** Code was copied
out of it (`ColorParam.h`, `SharedClock.{h,cpp}`, the effect functions in the
fragment shader); nothing goes back.

## Knowing the corners is the whole architectural win

SliceEdge has to *discover* the slice outline, which is why it marches 4
directions per pixel and why its `MaxSampleDist` is capped at 48 texels — see
`../SliceEdge/CLAUDE.md` → "Performance discipline", where that march has
repeatedly been the cause of high GPU%. Outliner already has the 4 corners, so
three separately expensive things collapse into closed-form arithmetic:

1. **Distance to the boundary.** A convex quad is the intersection of 4
   half-planes, so for an interior point the distance to the boundary is
   exactly `min()` of the 4 point-to-line distances. No marching, no cap. This
   is also what delivers the documented guarantee — *"pixel accurate and
   always stroked on the inside of the slice ... you will never get bleed on
   neighboring slices"* — for free rather than as an approximation.
2. **The perimeter coordinate** the Chaser/Rainbow effects walk: nearest edge,
   project onto it, add the cumulative edge lengths, divide by the perimeter.
   **Exact for any convex quad, rotation included.** SliceEdge's
   `perimeterCoordinate()` can only approximate this and says so in its own
   comment; Chaser/Rainbow therefore look *better* here than in SliceEdge on
   rotated or non-rectangular slices.
3. **Per-slice animation offsets** (direction, Fan, Randomise) — resolved once
   per frame in C++, not per pixel.

### Winding is normalised, not assumed

Whether `v0→v1→v2→v3` runs clockwise *on screen* depends on the winding
Resolume happened to write into the XML **and** on the Y flip. The shader
computes the signed area and flips `t` when needed, so "increasing `t` means
clockwise" always holds and the documented direction rule can't silently
invert on someone else's screen setup. This is exactly the class of quiet
mirroring that already cost Chaser a full round of work (repo-root
`CLAUDE.md` → "Composition coordinates are top-left").

### Per-pixel cost discipline

`main()` is ordered deliberately: bounding-box reject (4 compares, row 3 of
the slice texture) → `PointInQuad` → `break`. **All the expensive derivation
happens once, outside the loop, for the single containing slice.** On an
80-slice wall that is N cheap rejects plus one exact derivation, not N
derivations. If GPU% is ever reported as high, check that this ordering hasn't
drifted before assuming anything architectural.

## What's different from Chaser

- **Sequence entry 0 is `All Slices`, and it means gate = 1.0.** Chaser with
  no sequence selected lights nothing; an outliner with no sequence must
  outline *everything*. That inverted default
  is deliberate — don't "fix" it to match Chaser. It also means
  `userSequenceIndices` is offset by one from the dropdown index.
- **No `Scaling` param.** Mask/Fill/Stretch is about how clip content maps
  into a slice; Outliner draws its own colour, so the concept doesn't apply.
  `Show Original` covers the "let the picture through" case instead.
- **The sequence gates the outline, not the slice.** Sequence/Pattern +
  Step/Echoes/Sustain/Release resolve a per-slice gate exactly as in Chaser,
  and that gate multiplies the outline's alpha. Phase/Speed/Length/Count
  animate the line independently. The two multiply — that combination is the
  whole point of this plugin and was confirmed with the user before building.
- **Randomise is a deterministic hash of the slice index**, not a real RNG.
  A saved composition must come back with the identical scatter. (`../Random/`
  has the opposite requirement and correctly uses `std::mt19937` — these are
  not the same case, don't unify them.)
- **`Speed` is a free-running rate in loops/second off `SharedClock`, added
  to `Phase`.** It is deliberately *not* a multiplier on Phase — see below.

## View: which slices this instance works on

`View` is parameter **1**, right after `Project` — the user accepted that it
shifts every later index by one more (an older composition comes back one slot
out of place, as when `Project` was added). Entry 0 is **`All`** = every slice
minus the editor's `hiddenSlices`, i.e. exactly what Outliner drew before views
existed. Entries 1..N are the custom `"views"` the editor writes into the
sequence file (`{name, slices}`; `slices` = the slices *visible* in that view).

- **A custom view is the whole world for that instance.** Only its slices are
  outlined, and only they are uploaded, so only they take part in the
  first-match-wins hit test — a slice that sits under another one in `All`
  becomes reachable in a view that leaves the top one out (same mechanism as
  `hiddenSlices`).
- **A view is NOT filtered by `hiddenSlices`.** It is an explicit list, and
  hiding the big full-stage slice in `All` while giving it a view of its own is
  exactly the setup views make possible.
- **Per-slice values are keyed so a slice looks the same in every view.** The
  key is the slice's position in `All` (file order minus hidden), so in `All`
  it is the old index `i` and nothing changes; a slice only in a view (hidden
  in `All`) gets a key past the end of `All`, by file order. The wall centre
  (left/right direction, `Fan`) is measured over `All` too, not over the view.
  Consequences worth knowing before "fixing" them: `Odd/Even` alternates by
  the slice's place in the whole wall, not within the view, and `Fan` ripples
  out from the wall's centre even in a one-sided view. Changing either would
  make a slice change look when you switch view mid-show.
- **An empty view draws nothing.** With `SliceCount 0` the shader passes the
  clip through (the right failure mode when no slices loaded at all); for an
  empty or unmatched view that would flash the whole clip onto the wall, so the
  plugin uploads one column with an inside-out bounding box instead, which
  every pixel rejects.
- **`All` with every slice hidden ("Hide all") draws no outline either**
  (2026-12-13). The guard above only covered custom views, so `All` with every
  loaded slice in `hiddenSlices` fell into the passthrough and showed the whole
  clip. `drawNothing` now covers both cases with the same inside-out column, so
  every pixel takes the "outside every slice" path and Show Original still
  applies. Logged once per transition (`Outliner: all N loaded slices are hidden
  in the editor; no outline is drawn` / `slices visible again`); the status file
  carries `allHidden: 1` while it holds. Zero slices loaded keeps the passthrough.
  Leaving the state logs `slices visible again` only when slices really became
  visible; switching to a custom view logs `view '<name>' selected (left All
  with every slice hidden); N slice(s) in it`, and a screen setup that dropped
  to 0 slices logs `no slices loaded any more (were all hidden); the clip
  passes through`.
- **Load problems are named in the log, not hidden in a count.** A readable
  screensetup file that is not valid XML logs `Outliner: screensetup PARSE FAILED:
  <file> -- 0 slices, ...`; an `AdvancedOutput.xml` whose `presetFile` points at a
  preset that is in neither `Presets/Advanced Output/` nor `Presets/screensetup/`
  logs `Outliner: preset '<name>' (presetFile in <file>) not found (or not valid XML) in <both paths>`
  (from `MissingPresetInfo`, the optional last argument of the parser copy). A
  sequence file that fails to parse logs `Outliner: sequence file PARSE FAILED: <file>`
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
- **Pinned by NAME, same rules as Sequence.** `selectedViewName` is
  authoritative, `""` means `All` (so a custom view literally named "All" stays
  distinct). A placeholder-only list (missing or half-written file, or a
  project without views) draws `All` but keeps the remembered name; a view
  deleted in the editor falls back to `All`, logged. `Project`'s setter
  reloads the file before `View`'s saved index is applied, so a restored
  composition resolves `View` against the right project's list.
- `"envelopes"` are parsed (the parser is the shared verbatim copy) but nothing
  in Outliner plays them yet.

Verified without Resolume by driving the **real plugin class** (constructor →
setters by name → `InitGL` → `ProcessOpenGL` into an FBO) against a fake
`$HOME`, so the pre-change build and this one render through the identical
path: `All` is **byte-identical** to the pre-change build with and without a
hidden slice and with a pattern gating it, views draw nothing outside their
slices, and inside them every pixel equals the `All` render.

## Mode: Pixel / Filled

`Mode` is parameter **8**, right before `Width`, with `Fill` at **10** right
after it — inserting both shifted every later index by two (the user accepted
it, same trade as Project and View; an older composition comes back with
everything from Width on two slots out of place). Current table: Mode 8,
Width 9, Fill 10, Color 11–14, Feather 15, Glow 16, 2nd Edge 17, Inner Color
18–21, Inner Opacity 22, Animate 23 … Effect Speed 44.

- **Pixel** is the old behaviour, untouched: a stroke `Width` px wide on every
  slice. Byte-identical to the pre-change build in every combination tested.
- **Filled**: the stroke is `Fill × inset` wide, where the **inset** is the
  slice's own largest distance from its boundary (the radius of the biggest
  circle that fits). So one slider fills every slice to the same *fraction* of
  the way in — at `Fill 1` every slice is solid right to its centre, a 24 px
  strip and a 500 px panel alike. That is the point: no `Width` can do it on a
  mixed wall, because any Width that fills the strips is a thin ring on the
  panels.
- **The inset is solved exactly in C++, once per reparse** (`SliceInset`, a
  closed-form LP: the optimum has 3 of the 4 edge constraints tight, so try the
  4 triples and keep the best feasible one), and uploaded as a 5th texture row.
  Not "half the shorter side": that is wrong on a rotated slice and meaningless
  on a trapezoid. The shader's `d` is exactly `min()` of the 4 edge-line
  distances, so `d <= inset` for every pixel and `Fill 1` covers the slice with
  no epsilon needed.
- **Width is hidden in Filled and Fill in Pixel** (`SetParamVisibility`,
  `raiseEvent=true`, same rule as Chaser's Sustain/Release under an envelope).
  Not yet confirmed in Resolume that the panel hides them live; if it doesn't,
  the idle one simply does nothing.
- **`Fill` defaults to 1**, so switching Mode to Filled looks filled at once.

How the rest behaves in Filled (all rendered and looked at, see below):

- **Feather / Glow** stay in pixels and soften the stroke's inner edge, as in
  Pixel. At `Fill 1` there is no inner edge left, so they do nothing.
- **2nd Edge** is still stroke–gap–stroke of width `w`, and `w` now scales
  with the slice, so the second stroke only fits while `Fill` is below about
  0.4. Above that it runs past the centre and disappears — by `Fill 1` the
  first stroke is the whole slice anyway. Documented, not "fixed".
- **Animate** keeps working and looks good: each interior pixel takes the
  perimeter coordinate of its nearest edge, so the travelling line becomes a
  wedge sweeping round the filled slice.
- **Effects** (Rays / Side To Side / Up & Down / Chaser / Rainbow) colour the
  filled area exactly as they colour a stroke.
- **Inner Color / Inner Opacity / Show Original** apply to what the stroke
  leaves uncovered, i.e. less and less as Fill grows, and nothing at `Fill 1`.

Verified on a synthetic asymmetric wall with a 1600×24 strip, two rotated
slices (one with reversed winding), a trapezoid, a 60 px square and a nested
slice. An independent Python check (first-match ownership, `d` at the pixel
centre, brute-force inset) found: at `Fill 1` every owned pixel of all 9 slices
is alpha 255; at `0.25` and `0.5` the lit/unlit boundary sits at
`Fill × inset + 0.5` px (the smoothstep midpoint) to within a pixel on every
slice; zero lit pixels outside all slices at every Fill.

## Per-slice directions (`directions` key)

The derived plugin file (`ChaserSequences.json` and every
`ChaserSequences - <name>.json`) may carry an optional top-level key, the same
one Wiper reads — the format is defined once, in `../Wiper/CLAUDE.md` →
"Per slice: Auto, or the `directions` key":

```json
"directions": [ { "slice": "Slice 1", "wiper": "…", "outliner": "auto|cw|ccw|mirrored" } ]
```

Outliner reads only `"outliner"`. It changes **which way the animated line
travels**, nothing else (stroke, gate, Fan/Randomise offsets, effects are
untouched):

- **auto** (also: key missing, slice not listed, unknown or non-string value)
  — today's rule, unchanged: right of the wall centre clockwise, left
  counter-clockwise, within 1 px of the centre mirrored.
- **cw / ccw** — clockwise / counter-clockwise **on screen**, whatever the
  XML's winding (the shader's winding normalisation makes `t` run clockwise),
  rotation included.
- **mirrored** — two lines leave the start point together, one each way, and
  meet on the opposite side of the perimeter (`t = 0.5`). Same drawing as
  Auto's centred slice.

**How it composes with the panel toggles.** A directions entry replaces only
the *base* direction, in the encoding the shader already had (`+1` cw, `-1`
ccw, `0` mirrored, row 2 `.y` of `SliceData`); `Flip Direction` and `Odd/Even`
then negate it exactly as before, i.e. they combine as **XOR**: cw + Flip runs
ccw, cw + Flip + an odd slice key runs cw again. **Flip and Odd/Even do
nothing to a mirrored slice** (−0 is 0) — it already runs both ways, and that
is what Auto's centred slice has always done under Flip. Wiper's mirror-v/h
reverses to edges → centre under Flip; Outliner's mirrored doesn't converge
the other way. Adding that would be new shader behaviour, and it would also
change Auto's centred slices under Flip, so it was left out.

The start point stays `v0`, the slice's first XML vertex (top-left of an
unrotated slice). The reference says Outliner's line "always starts at the top
of the slice"; for an unrotated slice that is the same corner, for a rotated
one it is whichever vertex Resolume wrote first. Not changed here because it
would move every existing composition's line.

Mechanics, all in `ProcessOpenGL` / `ReloadSequenceFileIfChanged`:

- Parsed by `src/DirectionsParser.{h,cpp}`, a **byte-identical copy of
  Wiper's** (md5 equal), on exactly the sequence file's mtime gate, right after
  `ParseSequenceFile` — one editor save changes sequences and directions in the
  same frame. `SequenceFileParser` is untouched and stays identical to
  Chaser's; it already skips unknown keys.
- Only non-auto entries are kept, in a name → direction hash map. An older file
  leaves it empty and the per-slice loop never looks a name up. A broken
  (half-written) file, a deleted file and a removed key all empty it → Auto.
  A broken file is no longer silent: `ParseDirectionsFile`'s return value is
  checked and a failure logs `Outliner: slice directions PARSE FAILED: <file>
  -- every slice on auto direction` (2026-12-13).
- Names match the XML's UTF-8 names with `\uXXXX` fully decoded (the
  DirectionsParser does that; the shared SequenceFileParser does not — see
  `../Wiper/CLAUDE.md`). The load log line now ends "…, N slice direction(s)
  from <file>"; an entry naming a slice that isn't on the wall is silently
  unused.
- The direction is per **slice name**, so it is the same in every View, like
  the slice's key.
- No shader change was needed: the shader already drew `dir` +1 / −1 / 0.
  The change is C++ only, so loading it means restarting Resolume (a rebuilt
  bundle is not reloaded by re-adding the effect); after that, editing the key
  is live like any sequence edit.

Verified without Resolume (real plugin class, fake `$HOME`, pre-change build
vs this one):

- **No `directions` key → byte-identical** to the pre-change build: 80/80
  renders across the Phase B walls (with/without a hidden slice, gated, every
  view), the Filled wall, Pixel and Filled, every Effect (Effect Speed and Speed
  pinned to 0), Flip with and without Odd/Even. A key holding only auto /
  unknown-slice / bad-value entries is byte-identical too.
- On a wall with left/right/centre slices, a 30° and a 90° rotated slice and a
  reversed-winding rotated one, measured against geometry computed
  independently (perimeter coordinate walked clockwise on screen from `v0`;
  head = brightest pixels; motion = the head's angle around the slice centre
  between Phase 0.20 and 0.23): cw puts the head at `t = Phase` with the tail
  behind it and moves clockwise, ccw at `t = 1 − Phase` moving
  counter-clockwise, mirrored shows two heads at `Phase` and `1 − Phase`
  moving apart — on every slice, rotated and reversed included. cw and ccw
  brightness profiles along the perimeter are reflections `t → 1 − t` of each
  other.
- Full-frame byte equalities: all-cw + Flip = all-ccw; all-ccw + Flip =
  all-cw; all-mirrored + Flip = all-mirrored + Odd/Even = all-mirrored; all-cw +
  Odd/Even = a file with even keys cw and odd keys ccw; all-cw + Odd/Even +
  Flip = all-ccw + Odd/Even. A mixed file matches the uniform renders pixel for
  pixel inside each slice, and nothing is lit outside the slices.
- Reload: the key is picked up, edited, removed and the file deleted live on
  the mtime gate; an unchanged mtime does not reparse; `"Leva \u010d"` matches
  the UTF-8 name.

## 1024 slices, and keeping the frame cheap at that size

`kMaxSlices` is **1024** (was 256), the same cap as Chaser. The texture is
1024 × 5 RGBA32F; `InitGL` reads `GL_MAX_TEXTURE_SIZE` (16384 on the M3 Pro,
and GL 4.1 core guarantees at least that) and caps to it if a driver ever
reports less. Slices past the cap are dropped in file order **and logged**,
once per distinct count (`Outliner: 1100 visible slices, only the first 1024
…`), for `All` and for a custom view alike — a silent cut reads as "these
slices are broken".

What made 1024 slices expensive was CPU, not GPU, and all of it was string
and list scanning per frame. Measured at 960–1024 slices (16-step sequence
lighting half the wall, Echoes 8, 64 hidden slices):

| | before | after |
|---|---|---|
| All + sequence | 4.2 ms/frame | 0.13 ms |
| a 924-slice view | 5.7 ms | 0.18 ms |

- The gate loop asked "is slice X in step N" against the step's name list —
  now a hash set per step, built once per sequence reparse
  (`RebuildStepSets`, same fix as Chaser).
- The hidden filter and the view's name test are hash-set lookups, and the
  view path's "where is this slice in All" was a linear search per slice
  (O(N²)); it is now an index built in the same pass.
- `QuadArea` and the inset are cached per reparse
  (`RebuildSliceGeometryCache`); the column sort used to recompute the area
  twice per comparison. `ProcessOpenGL` rebuilds the cache if its size ever
  disagrees with the slice list, so a stale cache can't be indexed.

The GPU side is ~9 ms/frame for a full 1920×1080 frame covered by ~1000 slices
(every pixel walks the bounding-box rejects of every slice). That is the next
cost if a 1000-slice wall is ever real — a coarse screen-space grid of slice
lists would be the fix — but it is not new: the per-pixel loop is unchanged.

## Moving the line: two routes, both seamless at the loop point

This was got wrong once and the fix is load-bearing, so don't undo it.

**The mistake:** `Speed` started life as a multiplier, `head = Phase * Speed`.
That has two failure modes and the user hit both within an hour:

1. With Phase static, Speed multiplies zero — *"Speed pa nič ne naredi
   sploh."* The one control that sounds like it should make things move was
   the one control that couldn't.
2. With Phase animated on the timeline, `Phase * Speed` sweeps 0..Speed. When
   the timeline snaps back to 0 the shader's `fract()` lands on a *fraction*
   of a loop instead of a whole one, so the line visibly jumps every cycle —
   for every Speed that isn't an exact integer.

**The fix:** the two routes are now independent and additive, and the shader
receives their sum in the `Phase` uniform.

- **`Phase`** — host-driven (timeline / BPM Sync / FFT). One 0..1 sweep is
  exactly one trip around the perimeter, so the snap back to 0 lands on the
  identical `fract()` value. This only holds *because* Speed no longer scales
  it.
- **`Speed`** — free-running loops/second off `SharedClock`. A clock that
  never resets cannot jump. Defaults to 0 so a purely timeline-driven setup
  behaves exactly as authored, and so adding the effect never starts moving
  on its own.

**`Fan` and `Randomise` are static spread controls, not animation sources.**
Animating either always jumps at the loop point, because each slice's offset
is a different non-integer fraction of the perimeter — there is no value of
Fan that makes an animated Fan loop cleanly. If the user reports a jump,
check what they are animating before touching anything else.

**`Speed` is redundant for a timeline-driven workflow** and the user said so:
animating Phase with Resolume's own animator already exposes a cycle duration.
It is kept because it defaults to 0 (so it costs nothing), because it is the
only route to motion with no host animation at all, and because the real
product's panel has it too. If it is ever removed, remove the free-run term,
not the Phase term.

Verified numerically rather than by eye: render the frames either side of the
loop point offscreen (see "Verifying without Resolume") and compare mean
per-pixel delta against a same-sized step elsewhere. A 0.02 step across the
loop measured 0.418 against 0.376 for a 0.02 step away from it, and ~0.84 for
0.04 steps — strictly proportional to step size, i.e. no discontinuity.

## Fan is a wall-scale control and needs a wall to be judged

The user asked what Fan is even for, having tested it on a 4-slice setup where
it does essentially nothing visible. That reaction is correct for 4 slices and
tells you nothing about the parameter. The docs say it outright — *"This
creates a very nice fluid looking result with lots of slices."*

Fan is the only control here that acts at the scale of the **whole wall**
rather than a single slice: the phase offset grows with each slice's distance
from the wall's centre, so on a real wall the motion propagates outward as a
ripple. Rendered offscreen on a synthetic 9×5 grid at one instant:

- **Fan 0** — all 45 lines sit at the identical point of their own perimeter.
  Rigid, everything-at-once, reads as mechanical.
- **Fan 1** — visible concentric rings of same-phase slices; animate Phase and
  it becomes a wave travelling out from the middle.
- **Randomise 1** — also breaks the lockstep, but with no structure at all.

The distinction worth keeping: **Randomise destroys spatial correlation, Fan
creates it.** And both differ from a sequence in that every slice stays lit —
only the line *inside* each one moves — which is what makes Fan usable when
the wall has to stay on and a chase isn't an option.

If a wall-scale parameter is ever in question again, generate a synthetic
multi-slice ScreenSetup XML (only `<Screen><layers><Slice>` with a `Name`
param and an `<InputRect>` is needed — the parser ignores everything else) and
render it offscreen. Judging one of these on the user's 4-slice test setup is
how you reach a wrong conclusion confidently.

## Parameter notes

- **`Feather` does not disappear when `Animate` is on**, unlike the real
  product. It is simply inert in that mode; don't chase this as a bug. (FFGL
  2.x *does* have `SetParamVisibility` — Width/Fill use it — so hiding Feather
  is possible if it is ever asked for.)
- **Ranges were tuned down once, after the user reported "prevelik range".**
  `Feather` is 0–64 px (was 256, which washes a 10 px stroke out entirely
  well before the slider's midpoint), and `Fan` spreads by at most *half* a
  loop (a full loop wraps back onto itself, so the top of the slider was
  indistinguishable from the bottom and all the visible change was crammed
  into the first few percent). When a control "has too much range" here, the
  question to ask is what fraction of the slider produces visible change —
  not what the number says. **Part of that complaint was a bug, not a range:**
  every ranged param (Width, Feather, Speed, Count, Effect Cycles, Effect
  Speed, Echoes) was `Denormalize`d although the host already sends real
  units, so a Feather reading "2" was 128 px and a fresh instance started at
  Count 8 / Effect Cycles 16. Fixed with `AddRangedParam` (root `CLAUDE.md` →
  "`SetParamRange` means the parameter speaks REAL units"). Re-judge any range
  complaint from before that fix with the fix in place before shrinking a range
  further.
- **`Count` and `Effect Cycles` are sliders, rounded where consumed.** Both
  were integer steppers. `Effect Cycles` is now rounded before it reaches the
  shader, which it never was: Chaser wave and Rainbow multiply the perimeter
  position by it and Rotating Rays the angle, and both coordinates jump from 1
  back to 0 somewhere on the slice, so a fractional value leaves a hard colour
  seam there.
- **Slices upload smallest-quad-first, but per-slice values stay in file
  order.** The Randomise hash, Odd/Even and fan are keyed on the file-order
  key (the slice's position in `All`, see "View"); only the texture columns are
  permuted (`columnOrder`), so nested slices become reachable without changing
  how any saved composition looks.
- **Colors are `FF_TYPE_HUE/SATURATION/BRIGHTNESS/ALPHA`, four consecutive
  params each** — the only combination Resolume renders as its native
  single-swatch picker. See `src/ColorParam.h` (copied from SliceEdge).
- **`Show Original` off = outlines on an empty frame**, which is what makes
  them usable as a mask, and is why no separate Source bundle was built
  (confirmed with the user). `Show Original` on + `Inner Opacity` 1 +
  `Inner Color` gives solid coloured slices with outlines on top.
- **`2nd Edge`** is a concentric second stroke one gap further in: stroke,
  gap, stroke, each of width `Width`, so it is centred at `d = 2.5 * Width`.
  In Filled mode the same with `Fill × inset` (see "Mode: Pixel / Filled").
- **`Glow` is a single-pass approximation**, same as SliceEdge: it widens the
  band's outer falloff, it is not a real blur pass. If a stronger glow is
  wanted, a real blur pass is the documented next step, not a bigger falloff
  hack.

## Deliberate verbatim copies

`src/ScreenSetupParser.{h,cpp}` and `src/SequenceFileParser.{h,cpp}` are
copied from `../Chaser/`, `src/DirectionsParser.{h,cpp}` from `../Wiper/`
(byte-identical — a fix to it goes into both copies), `src/ColorParam.h` and
`src/SharedClock.{h,cpp}` from `../SliceEdge/`, and the effect functions in
`shaders/outliner.frag` from `../SliceEdge/shaders/edge.frag`. No shared library — same confirmed choice as
Bumper/Random (see `../Bumper/CLAUDE.md` for why). **A fix to the
ScreenSetup parsing now has to be applied to four copies**, not three.
`src/SequenceFileParser.{h,cpp}` is kept **byte-identical** to Chaser's,
including the `"views"`/`"envelopes"` parsing it gained with View — take
Chaser's copy verbatim rather than editing this one.

**tinyxml2 is vendored differently here**, and that is not an oversight.
`Chaser/`, `Bumper/` and `Random/` each carry it as their own git submodule;
this folder carries `vendor/tinyxml2/tinyxml2.{h,cpp}` as two plain committed
files. It is two files, so a submodule buys nothing but a clone step that can
fail, and it makes this plugin buildable from a plain zip of the folder plus
`vendor/ffgl`. Don't convert it to a submodule for consistency's sake —
consistency across the five is exactly what this repo trades away on purpose.

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target Outliner
cmake --build build --target install_dev
```

Same shader-reload caveat as every other plugin here: shaders are read from
disk only in `InitGL`, so **remove and re-add the effect** (or restart
Resolume) after any shader edit.

## Verifying without Resolume

The shader math was checked before the user ever opened Arena, by rendering
the real `shaders/outliner.{vert,frag}` against the real `AdvancedOutput.xml`
in an offscreen CGL context and comparing the lit rectangles to the parsed
quads numerically. That is the cheapest way to settle a "positions look
wrong" question — repo-root `CLAUDE.md` records why a screenshot beat several
rounds of reasoning, and this does the same thing without needing the user.

Worth rebuilding that harness if geometry is ever in doubt: an offscreen
`CGLCreateContext` + FBO + the same `SliceData` upload the plugin does, dumped
to raw RGBA and turned into a PNG. No Resolume, no GUI.

Since View, the harness drives the **real plugin class** (constructor →
setters *by name* → `InitGL` → `ProcessOpenGL` into an FBO) against a fake
`$HOME`, so an old and a new build render through the identical path even when
their parameter indices differ. Two traps worth knowing before trusting an
"old vs new" diff:

- **`Effect Speed` defaults to 1 and runs off the shared wall clock**, so any
  render with an Effect on differs from run to run. Pin `Effect Speed=0` (or
  `Speed=0` for Animate) before comparing bytes; otherwise a correct build
  "fails" at random.
- A harness that fills `allSlicesFromFile` directly must call
  `RebuildSliceGeometryCache()` (or let `ProcessOpenGL`'s size guard do it).

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/Outliner-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Fields: project, view, sequence, pattern, step, stepIndex, stepCount (0/0 when Sequence is `All Slices`), slices (the drawn set, i.e. the view), geometryFile, and `allHidden: 1` only while `All` is selected and every loaded slice is hidden (absent otherwise). **No `envelope`** — Outliner plays none.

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
Resolume/FFGL specifics over guesses.
