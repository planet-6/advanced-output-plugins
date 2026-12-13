# Wiper — native FFGL plugin for Resolume Arena (macOS)

Shown in Resolume as **"Planet 6 Wiper"**, ID **`P6WP`** (never change the ID —
saved compositions reference the effect by it, see the root `CLAUDE.md`).

On each step of the chosen sequence, a **gradient band sweeps across the slices
of that step**, each slice along its **own** axes, so a rotated slice wipes
along its own length rather than along the composition's x or y.

Built from the [Hybrid Constructs Chaser suite](https://hybridconstructs.com/support/chaser/plugins/)
documentation ("Wiper" and "Directions"). Sibling of `../Chaser/` — same "read
the ScreenSetup XML from disk, one instance covers the whole wall, mtime-gated
live reload" foundation, same `ChaserSequences.json`, same Project / Pattern /
Sequence / Envelope dropdown rules. **Read `../Chaser/CLAUDE.md` first** for that
foundation; this file only covers what's different. The slice-local coordinate
comes from `../Tiler/`'s inverse-bilinear solve — read `../Tiler/CLAUDE.md` →
"The one genuinely new piece of maths" before touching it.

## The panel

Flat, no groups, in this order (= FFGL index order, = what a saved composition
stores — **append, never insert**, once a composition with Wiper exists):

| # | Param | Type | Notes |
|---|---|---|---|
| 0 | Project | option | hidden and ignored since 2026-12-08 (root `CLAUDE.md`) |
| 1 | Pattern | option | `Off` + generated patterns; wins over Sequence |
| 2 | Sequence | option | user sequences; `All Slices` when there are none |
| 3 | Step | 0..1 | externally driven (BPM Sync / Timeline / FFT). Auto only |
| 4 | Mode | option | `Auto` / `Manual` |
| 5 | Next | event | Manual only: each hit wipes the next step once |
| 6 | Speed | 0.05..5 **s** | Manual only: duration of one wipe, real units (`AddRangedParam`) |
| 7 | Length | 0..1 | band (gradient) length as a fraction of the slice |
| 8 | Overlap | 0..1 | Auto only: next step starts before this one finishes |
| 9 | Loops | 1..8 | Auto only: passes through the sequence per Step 0→1, slider, rounded |
| 10 | Envelope | option | `Linear` + editor curves: the edge POSITION over time |
| 11 | Flip Direction | bool | every slice the other way |
| 12 | Odd/Even | bool | flip every other **step** |
| 13 | Swap Directions | bool | horizontal ↔ vertical |
| 14 | Show Original | bool | the clip outside the slices instead of black |

**No `Scaling`.** The reference has Fill/Mask. When Wiper was built nothing in
this repo implemented anything but Mask; Chaser, Bumper and Random have since
gained real Fill/Stretch (Phase D, default Mask), but Wiper was built without
the slot. Adding Fill one day
means appending a param, not shifting any.

Auto ↔ Manual swaps which controls are visible (`UpdateModeParamVisibility`):
Auto shows Step/Overlap/Loops, Manual shows Next/Speed — the reference panel's
own swap. Same `SetParamVisibility` mechanism as Chaser's Sustain/Release, safe
from inside a setter. *Not yet confirmed in Resolume that the panel follows it
live*; if it doesn't, every control still does exactly what it says.

`Speed` is a **duration in seconds** (bigger = slower), named after the
reference's control. Range 0.05–5 s on purpose: a Resolume slider is dragged,
not typed, and every useful hit lives between a snap and a slow sweep — see
`../ColorGrade/CLAUDE.md` → "Why the ranges are narrow". `Loops` is a
`FF_TYPE_STANDARD` slider holding the raw float (rounded where consumed), never
`FF_TYPE_INTEGER`, for the same reason `Echoes` isn't (root `CLAUDE.md`).

## What a wipe looks like

A **comet**: brightness is 1 exactly at the leading edge and falls linearly to
0 over `Length` behind it; ahead of the edge it is 0. The edge travels in
slice-local units from 0 to `1 + tail`, so the band **enters from outside and
leaves completely** — at the start and the end of a wipe nothing of the slice
is lit. That is what the reference's demo frames show (a bright edge with a
fading tail, dark on both sides), and it is what makes a chase read as motion.

- `tail = 0.01 + 0.99 × Length`. Length 0 is therefore a thin line (1 % of the
  slice), not nothing; Length 1 is a tail as long as the slice.
- **The drawn tail is never thinner than 1.5 px** along the wipe
  (`EffectiveTail`, in `WipeMath.cpp` and the shader alike). Without it, a
  Length-0 band on a 100 px slice is 1 px wide and falls *between* two pixel
  centres for most edge positions — the render harness caught exactly that:
  the slice showed nothing at all. Rule for any future "thin line" control:
  floor it in pixels, not as a fraction of the slice.
- The output is `clip × brightness` (premultiplied), so the band is the clip
  itself — colour it with the clip or with a Resolume effect after Wiper.
- **Show Original** decides what happens **outside every slice**: off = black
  (Wiper doubles as a wall mask, like Chaser), on = the clip passes through.
  Inside a slice the wipe always gates; showing the original there too would
  make the band invisible (`clip × 1` next to `clip`). That reading of the
  reference's control is ours — confirm with the user if it ever surprises him.
- **A fresh instance at Step 0 shows a black wall.** Step 0 is the instant
  before the band enters. That is correct, not broken — but it looks broken,
  so check Step (and BPM Sync on it) before anything else when someone reports
  "Wiper does nothing". With no slices loaded at all the clip passes through
  untouched (Chaser's rule), which is a different failure.

## Timing

All timing is decided **once per frame in C++** (`src/WipeMath.{h,cpp}`); the
shader only draws bands at the edge positions it is handed. `WipeMath` is free
functions with no GL and no plugin state, so `tools/test_wiper.cpp` drives the
exact code the plugin runs.

### Auto: Step, Loops, Overlap

`position = Step × Loops × stepCount`, wrapped into one pass. Step `k` of the
sequence starts its wipe at position `k` and the wipe lasts

```
duration = 1 / (1 − Overlap)   steps      (Overlap clamped to 0.95 → at most 20 steps)
```

so the Overlap slider **is** the overlap fraction: at 0.5 the next step starts
when this one is half done; at 0 wipes run back to back, each exactly one step
long. Loops only changes how many passes one Step 0→1 sweep plays.

**The timeline is cyclic, deliberately unlike the reference.** The reference
warns that "on very high Loops and Overlap values, the loop might cut off
abruptly at the end": its wipes that run past Step 1 are cut. Here the look-back
wraps — right after Step goes 1 → 0, the last steps' wipes are still running —
so a BPM-synced Step that loops is seamless. Consequences worth knowing:

- The look-back is `ceil(duration)` steps and is **not** capped at the sequence
  length (Chaser's Echoes window is). With Overlap a wipe can outlive a whole
  pass, and the same step's previous wipe is then a real wipe still in transit.
- That also means a static Step shows wipes "from the previous pass" on the
  very first pass. Correct for a loop; mention it if the user is puzzled by a
  band at Step 0 with Overlap up.
- At most **4 wipes per slice** are drawn at once (`kMaxWipesPerSlice`, the 4
  lanes of texture row 2); the most recent win.

### Manual: Next and Speed

Each Next hit starts **its own** wipe of the next step at that moment, on an
instance-local `steady_clock` (Bumper's pattern; no shared clock — one instance
per wall). Wipes are independent: a second hit while the first runs neither
cancels nor restarts it. Finished wipes are pruned each frame; at most 64 are
kept in flight (a stuck trigger or an FFT-driven Next can't grow the list
without bound). Speed is read live, so changing it mid-wipe changes that wipe.

**Next is ignored in Auto mode.** A leftover MIDI mapping firing in Auto must
not queue wipes that would all play at once the moment Mode flips to Manual.

Step indices are re-wrapped against the **current** step count at render time,
so a sequence that got shorter while a wipe was in flight cannot index past its
end.

### Envelope

`Linear` + the editor's curves, pinned by name (same rules as Chaser). For
Wiper the curve is **the edge position over the wipe's time**, not an opacity:
`edge = curve(t) × (1 + tail)`. Steep = fast, flat = the edge holds still, a
falling curve runs the edge backwards. A curve that doesn't end at 1 leaves the
band parked inside the slice until the wipe's time is up, then it is cut —
the same "cut at the end of the step" rule Chaser applies to opacity curves.

## Direction

### In slice-local space, so rotation comes for free

The shader solves the slice-local `(u, v)` of every pixel with Tiler's
`InvBilinear` (copied verbatim, both of its traps included). `U` runs v0→v1 —
the slice's own left→right — and `V` runs v0→v3, its own top→bottom. Both turn
with the slice. So "wipe left→right" on a slice rotated 90° clockwise runs top
→ bottom on screen, exactly the reference's own example; rotated 90°
counter-clockwise it runs **bottom → top**, which is the case an axis-aligned
implementation gets wrong (it sees a tall slice and wipes down).

**Winding is normalised before the inverse, in both places.** If the XML lists
the corners anticlockwise, `InvBilinear` would silently swap U and V and every
horizontal wipe would turn vertical on somebody else's screen setup. The shader
swaps v1/v3 when the signed area is negative (Tiler's technique), and
`wipe::SliceExtent()` makes the **same** swap in C++ when it measures which
side is longer — the two must agree or Auto picks one axis and the shader
draws the other. A test (`Rev` on the render wall) has the corners reversed.

### Per slice: Auto, or the `directions` key

```json
"directions": [
  { "slice": "Slice 1", "wiper": "auto|up|down|left|right|mirror-v|mirror-h",
                        "outliner": "auto|cw|ccw|mirrored" }
]
```

An optional top-level key of the derived plugin file (`ChaserSequences.json`
and every `ChaserSequences - <name>.json`). The Sequence Editor's
**Directions** mode writes it (only slices not on Auto; no key at all when
every slice is on Auto); a slice with no entry is on Auto.

- **auto** — along the **longer** side, left→right / top→bottom in slice-local
  space. A square counts as tall (the reference's tie rule).
- **up / down / left / right** — the direction the band **moves**, in
  slice-local space (`left` starts at the slice's own right edge).
- **mirror-v / mirror-h** — from the slice's centre outwards, vertically /
  horizontally. Flip makes it edges → centre.

Then the panel toggles apply on top, per-slice directions included, as the
reference documents: **Swap** exchanges the axis, **Flip** reverses, and
**Odd/Even** reverses the wipes of odd steps (step index within the sequence:
steps 1, 3, 5 … — per *step*, unlike Outliner's per-slice Odd/Even). Flip and
Odd/Even combine as XOR. With an odd step count the alternation has a seam at
the wrap (step N−1 and step 0 are both even); that is the honest reading of
"every other step" on a cyclic sequence.

**Deliberately not the reference's Auto.** The reference's Auto wipes a tall
slice bottom → top and a wide one *away from the composition centre* (mirrored
when exactly centred). The brief for this plugin asked for left→right /
top→bottom, so that is what Auto does. Adding the centre rule is a change to
`ResolveBaseDirection` alone (it would need the wall centre passed in).

### Why `DirectionsParser` is its own file

`src/SequenceFileParser.{h,cpp}` is copied **byte-identically** into every
sibling, so a diff between plugins shows nothing — teaching it a key only Wiper
reads would break that. `src/DirectionsParser.{h,cpp}` parses the same file a
second time, only for this key (it is a few KB, once per mtime change). The
shared parser already skips unknown top-level keys, which is what made this
addable without touching it (`test_wiper.cpp` proves the shared copy still
parses a file carrying `directions`). `"outliner"` is parsed already so the
format is defined once; when Outliner learns per-slice directions it copies
this pair, as every other shared-shaped file here is copied.

Parser rules, all covered by the tests:

- key absent, or not an array → no directions, not an error;
- an entry that isn't an object, or has no non-empty string `slice` → skipped;
  a repeated slice → the first one wins;
- an unknown or non-string `wiper` / `outliner` value → `auto`, entry kept;
  values match case-insensitively with `_`/space as `-` (`"Mirror V"` works);
- broken JSON syntax anywhere, or trailing garbage → the whole list is empty
  (that is what a half-written file looks like);
- nesting deeper than 256 levels is refused, never recursed into;
- strings are decoded **fully** to UTF-8, `\uXXXX` and surrogate pairs
  included. That matters: the editor's server writes JSON with Python's
  default `ensure_ascii=True`, so every non-ASCII slice name (`Leva č`) arrives
  as escapes. The shared `SequenceFileParser` used to turn any non-ASCII escape
  into `?`, so such a slice never matched the XML's UTF-8 name in any plugin.
  **Fixed in all copies** (full `\u` + surrogate-pair decoding to UTF-8); see
  the root `CLAUDE.md` → "The derived plugin file and its parser".

## The texture

`SliceData`, RGBA32F, one column per slice (max 1024), **5 rows**:

```
row 0: x0 y0 x1 y1            row 3: reverse flag of each of those wipes
row 1: x2 y2 x3 y3            row 4: axis (0 = U, 1 = V), mirror
row 2: edge position of up to 4 running wipes, < 0 = none
```

A texture and never uniform arrays — the 4096-component limit that silently
killed Chaser's first version (`../Chaser/CLAUDE.md`). Slices are uploaded
**smallest quad first** (the shader's hit test is first-match-wins, so a nested
slice wins inside itself), with hidden slices dropped from the hit test too.
Only the containing slice runs the inverse-bilinear solve, so the per-pixel
cost is N cheap rejects plus one solve, as in Tiler.

## Deliberate copies

`src/ScreenSetupParser.{h,cpp}` and `src/SequenceFileParser.{h,cpp}` are
byte-identical copies of `../Chaser/`'s (md5 equal); `shaders/wiper.vert` is
`chaser.vert`; `Cross2`/`PointInQuad` are Chaser's and `InvBilinear` is Tiler's,
verbatim. tinyxml2 is **two plain committed files** under `vendor/tinyxml2/`,
following Outliner/Tiler — no `.gitmodules` entry for this folder. A fix to the
ScreenSetup parsing has to be applied to **every** copy (11 at the last count — see the root `CLAUDE.md` table of shared copies).

## Excluded on purpose (don't re-propose without asking)

- **Fill scaling** — see "The panel". Wiper is Mask only (Chaser/Bumper/Random have Fill/Stretch since Phase D; porting it here means appending a param).
- **View** — the reference's Wiper has none (View is Random / Outliner /
  Sampler / Tiler); a sequence already says which slices wipe.
- **The reference's centre-relative Auto** — see "Direction".
- **An internal clock in Auto mode** — Step is externally driven, Chaser's
  rule (`../Chaser/CLAUDE.md` → Architecture history #3).
- **Groups** (`SetParamGroup`) — the repo's flat-panel convention.

## Build / install / test loop

Run from **inside this folder** (its own CMake project root):

```sh
cmake -S . -B build
cmake --build build --target install_dev   # symlinks into ~/Documents/Resolume/Extra Effects
tools/run_tests.sh                         # WipeMath + DirectionsParser unit tests
```

Same shader-reload caveat as every plugin here: `shaders/` is read from disk
only in `InitGL`, so **remove and re-add the effect** (or restart Resolume)
after a shader edit. The XML and the JSON (directions included) live-reload
within a frame.

The log tells every fallback apart from a valid empty result (root
`CLAUDE.md` → "Fallbacks are loud"): `Wiper: sequence file PARSE FAILED`,
`Wiper: directions PARSE FAILED` (every slice on Auto, reported once; the
`loaded …` line then leaves the direction count out), `Wiper: screensetup
PARSE FAILED` and `Wiper: preset '<name>' … not found (or not valid XML) in …`
(re-checked once a second until it appears). `InitGL` logs the shader byte
counts first.

**Every slice hidden** (slices loaded, all in `hiddenSlices`) uploads one
never-hit column (a 1 px quad off the canvas, no wipes) with `SliceCount 1`,
so it looks exactly like hiding the slices one by one: nothing wipes, Show
Original decides what is outside. Before 2026-12-13 it passed `SliceCount 0`
and fell into the "nothing loaded" passthrough. Logged once per transition and
reported as `allHidden: 1` in the status file.

`tools/run_tests.sh` builds with UBSan and libc++'s debug hardening (bounds
checks on every container access, which the parser fuzzing relies on).
**AddressSanitizer is opt-in (`WIPER_ASAN=1`)**: on the machine this was
written on, even an empty `int main(){}` built with `-fsanitize=address` hangs
forever in dyld's initialisers — which, inside a test script, looks exactly
like an infinite loop in the parser under test. Check a trivial ASan binary
before suspecting the code.

## Verifying without Resolume

Verified offscreen before the user ever loaded it, with the root `CLAUDE.md`'s
method: the **real plugin class** (constructor → setters by name → `InitGL` →
`ProcessOpenGL` into an FBO) against a fake `$HOME` holding a synthetic wall,
`glReadPixels`, flipped so row 0 is the top of the composition. Plain white
input, so every pixel's red channel is the band's brightness × 255.

The wall is **not vertically symmetric** (everything sits in the top half) and
has, written by hand per slice, the *screen* direction its wipe must travel —
not derived from the plugin's code: wide/tall Auto, each of `up/left/right/
down/mirror-v/mirror-h`, a reversed-winding rectangle, a wide slice rotated 90°
clockwise (expected: down), one rotated 90° counter-clockwise (expected: up —
the discriminating case) and one rotated 30°, plus a nested pair. Each frame is
scored pixel by pixel against `band(along, edge)` computed from those screen
vectors, and also against the reversed direction and a Y-mirrored frame to
show the check can fail.

| case | result |
|---|---|
| Step 0.1 … 0.9, Length 0.5 | every slice 0.00 % mismatching pixels; the reversed direction would mismatch 23–93 % |
| Swap / Flip / Swap+Flip | 0.00 %; rotated slices follow their own axes |
| Length 0 / 1 | ≤ 1 % (one pixel row exactly on the edge); the thin line is visible on every slice |
| Envelope "Hold" at t 0.4 vs 0.6 | frames byte-identical (edge parked), both 0.00 % |
| Show Original | outside = clip exactly, inside unchanged |
| no `directions` key | every slice on Auto, 0.00 % |
| 2-step sequence, step 0 / 1 | only that step's slices lit |
| Odd/Even on step 1 (and with Flip) | every slice reversed (or back), ≤ 0.25 % (edge pixels) |
| Loops 2, Overlap 0.5 across the wrap | the previous pass's wipe still running at t .875 |
| Manual, one Next, rendered 500 ms later at Speed 1 s | edge at t ≈ 0.50 |
| Next hit in Auto, then Mode → Manual | black: nothing was queued |
| outside every slice, every frame | 0 pixels lit (no bleed) |

Rebuild that harness rather than reasoning about the shader whenever a
direction looks wrong; it is the same tooling `../Tiler/CLAUDE.md` describes,
with an `analyse.py` that knows the expected screen direction of each slice.

## Monitor status file (Phase D5)

Writes `~/Documents/Resolume Arena/Preferences/ChaserStatus/Wiper-<pid>-<instance>.json`
from `ProcessOpenGL` at most once a second and deletes it in the destructor,
for the Sequence Editor's monitor. Dropdowns are reported as the labels
Resolume shows. Fields: project, sequence, pattern, envelope, mode (`Auto`/`Manual`), step, stepIndex (Auto: the Step-driven position; Manual: the last Next-fired step), stepCount (0/0 with no sequence), slices, geometryFile.

Rules (subfolder only, so Preferences' mtime moves at most once, on the
first mkdir, and the Project dropdown is not re-listed; ≤1 write/s; atomic; locale-free numbers; never
throws) and the verification: `../Chaser/CLAUDE.md` → "Monitor status files".
`src/StatusWriter.h` is a byte-identical, header-only copy of Chaser's.

**Release by default (Phase D5).** `CMakeLists.txt` sets `CMAKE_BUILD_TYPE` to
`Release` when none is given; until then this bundle was built at `-O0`. See
`../Chaser/CLAUDE.md` → "Builds are Release by default".

## Communication norms

Same as `../Chaser/CLAUDE.md` — the user writes in Slovenian, does all in-app
testing and reports back with screenshots. What he sees is ground truth; what
he thinks caused it is a hypothesis. A wipe "going the wrong way" can be a
`directions` entry, Swap/Flip/Odd-Even, the reversed-winding normalisation, a
Y mirror, or simply Auto's left→right rule on a slice he thinks of as tall —
the per-slice log line (`Wiper:   slice[i] … local WxH`) says which side Wiper
measured as long.
