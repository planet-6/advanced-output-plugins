# Planet 6 Advanced Output plugins

Eleven FFGL 2.x plugins for **Resolume Arena on macOS** — eight video effects
and three blend modes — plus a companion web app, the **Sequence Editor**, for
authoring the data they read.

All eleven read Resolume's **Advanced Output** slice geometry
straight off disk, so one instance knows where every slice on the wall
actually is and can address them individually. That is the whole idea: instead
of one effect per slice, you drop one effect on a clip and it drives the entire
wall.

| Plugin | What it does |
|---|---|
| **Chaser** | Gates each slice's opacity according to a step sequence. The step is externally driven — Resolume's own BPM Sync, Timeline or FFT — so there is no internal clock to fight with. |
| **Bumper** | Chaser's foundation with a hands-on percussive transport (Next / Previous / Blast / Auto Reset) instead of an animatable Step. |
| **Random** | Chaser's foundation, periodically reshuffling a genuinely random subset of slices instead of following a sequence. |
| **Outliner** | Strokes an outline *inside* each slice, with optional tapered lines running around each perimeter. The sequence gates the outline; Phase / Length / Count animate the line on top of it. |
| **Tiler** | Fills each slice with a grid of animated pixel tiles — squares or circles, colored as a rainbow, a flat tint, digital rain or the clip's own content, with an optional grid. The sequence gates which slices tile at all. |
| **Sampler** | Fills every slice with one colour sampled from the picture underneath it (or, in Blend, a gradient between its four corners), so the wall glows with the main screen without showing the image. |
| **Wiper** | On each step of a sequence, a gradient band sweeps across that step's slices, each along its **own** axes, so a rotated slice wipes along its own length. Per-slice directions come from the Sequence Editor. |
| **Delayer** | Turns the sequence's step index into a time offset: the first step shows the input live, each later step a little later, the last one `Delay` late. On a left-to-right pattern any clip becomes a wave rolling across the wall. |
| **Chaser / Bumper / Random Blend** | Chaser, Bumper and Random as **blend modes**: instead of gating a clip's opacity, they chase an *effect's result* (or a layer) in over the untouched picture, slice by slice. |

Planet 6's live colour correction, **Color Grade**, knows nothing about slices
and lives in its own repository:
[planet-6/colorgrade](https://github.com/planet-6/colorgrade).

In Resolume's effect list the slice effects appear as **Planet 6 Chaser**,
**Planet 6 Bumper**, **Planet 6 Random**, **Planet 6 Outline**, **Planet 6
Tiler**, **Planet 6 Sampler**, **Planet 6 Wiper** and **Planet 6 Delayer**, so
they sort together and can't be mistaken for Hybrid Constructs' commercial
plugins of the same names. (Outliner is "Outline" there because FFGL caps a
plugin name at 16 characters.) The blends are not in the effect list at all:
they appear in the **Blend Mode** dropdown of every layer and effect, as **P6
Chaser Blend**, **P6 Bumper Blend** and **P6 Random Blend**. Saved
compositions are unaffected by names: Resolume stores a plugin by its
4-character ID, not its name.

---

## Download and use

Ready-made plugins are on
**[GitHub Releases](https://github.com/planet-6/advanced-output-plugins/releases/latest)**:
one zip with all eleven bundles (universal, Apple Silicon and Intel, macOS 11+)
and the Sequence Editor. Needs **Resolume Arena 7** with Advanced Output
(Avenue has none) and, for the editor only, **Python 3.9+**
(`xcode-select --install` provides it).

1. Quit Resolume Arena.
2. Download `P6-AdvancedOutput-<version>-macOS.zip`, unzip it and double-click
   **`Install.command`**. It copies the bundles into
   `~/Documents/Resolume Arena/Extra Effects` (the folder Arena scans), moves
   older copies to the Trash (or to Replaced Plugins if the Trash is not writable), removes the download quarantine and checks the
   signatures.
3. Start Arena. The effects are under *Planet 6* in the effects browser, the
   blends in every Blend Mode dropdown.
4. For the editor, move the `SequenceEditor` folder somewhere permanent and
   double-click `Start Sequence Editor.command` in it.

The bundles are ad-hoc signed, **not notarized**, so macOS blocks a downloaded
copy until its quarantine flag is removed. `Install.command` does that, but it
is not signed either: if macOS refuses to open it, use *System Settings >
Privacy & Security > Open Anyway* (on macOS 14 and older right-click > *Open*
also works), and allow Terminal access to Documents if asked. By hand instead:
`xattr -dr com.apple.quarantine` on the unzipped folder, then copy
`Plugins/*.bundle` into `~/Documents/Resolume Arena/Extra Effects`. The zip's
`INSTALL.txt` has the details and how to uninstall.

---

## Build from source and develop

### Requirements

- **macOS.** The plugins build a `.bundle` and are macOS-only by design; each
  `CMakeLists.txt` fails fast on anything else.
- **Xcode Command Line Tools**: `xcode-select --install`
- **CMake 3.21+**: `brew install cmake`
- **Resolume Arena** (Avenue has no Advanced Output, so the plugins would have
  nothing to read)
- **Python 3**: only for the Sequence Editor's local server

### Building

Clone with submodules. The FFGL SDK and tinyxml2 come in that way, and a clone
without them will not configure:

```sh
git clone --recurse-submodules https://github.com/planet-6/advanced-output-plugins.git
cd advanced-output-plugins
```

Already cloned without them:

```sh
git submodule update --init --recursive
```

Each plugin is a **fully independent CMake project** — its own `project()`
call, its own `build/`, its own `install_dev` target. Build only what you need:

```sh
cmake -S Chaser -B Chaser/build
cmake --build Chaser/build --target install_dev
```

All eleven:

```sh
for p in Chaser Bumper Random Outliner Tiler Sampler Wiper Delayer \
         ChaserBlend BumperBlend RandomBlend; do
    cmake -S "$p" -B "$p/build"
    cmake --build "$p/build" --target install_dev
done
```

Every plugin builds **Release** (`-O3`) when no build type is given;
`-DCMAKE_BUILD_TYPE=Debug` still wins.

`install_dev` **symlinks** the built bundle into
`~/Documents/Resolume/Extra Effects/` rather than copying it, so the next build
is live without reinstalling. Arena does not scan that folder by default: add
it once to the plugin folders in Arena's Preferences. Then *Preferences →
Video I/O/Effects → rescan effects*, or restart Arena.

### Tests and tools

- `Wiper/tools/run_tests.sh`, `Delayer/tools/run_tests.sh`: offscreen unit
  test suites.
- `tools/bench_slices/bench.sh <Plugin>`: offscreen bench (wall time per frame,
  CPU, memory) on a synthetic ~200-slice wall in a fake `HOME`;
  `tools/bench_slices/diff_vs.sh <Plugin> <other checkout>` compares the
  output pixel for pixel against another copy of the repo.
- `tools/bundle_smoke/bundle_smoke.sh <bundle>...`: loads built bundles the
  way Arena does (`dlopen`, `plugMain`, InitGL, a few frames), natively and
  through Rosetta.

### Making a release

`scripts/make_release.sh vX.Y.Z` builds all eleven plugins in separate
`<Plugin>/build-release` folders (the normal `build/` folders are left alone):
Release, universal arm64 + x86_64, macOS 11+, shaders copied into each
bundle's `Contents/Resources` (`-DP6_SHADERS_IN_BUNDLE=ON`; dev builds keep
reading `shaders/` from the source tree), ad-hoc signed and verified. It runs
the tests above, then writes `dist/vX.Y.Z/` with the zip, `SHA256SUMS` and
`RELEASE_NOTES.md` (from `release/RELEASE_NOTES-vX.Y.Z.md`, which has to exist).
It refuses uncommitted changes unless given `--allow-dirty`; `--skip-tests`
and `--per-plugin` (one extra zip per plugin) are optional. It does not tag,
push or publish: upload the `dist/` files to a GitHub release yourself.

Shaders are read **from disk at load time**, not embedded (a dev build reads
them from `shaders/` in the source tree, a release bundle from its own
`Contents/Resources`). Editing a `.frag`
needs no rebuild — but it does need the effect removed and re-added in Arena
(or an Arena restart), because shaders are only read once per instance load.

### Why the duplication is deliberate

Every plugin that reads slices carries its **own copies** of
`ScreenSetupParser.{h,cpp}`, `SequenceFileParser.{h,cpp}`, `StatusWriter.h`
and the point-in-quad shader logic, copied verbatim from Chaser rather than
shared through a library (Wiper and Outliner also share `DirectionsParser`,
and Tiler's inverse-bilinear solve has been copied into several shaders). A
shared "ChaserCore" was considered and rejected: these are eleven plugins
loaded into one host at the same time, and never being able to break ten
working plugins while editing an eleventh is worth more than avoiding the
copies. A fix to that logic has to be applied to each copy that needs it.

Even the vendoring differs on purpose: Chaser, Bumper and Random each carry
tinyxml2 as their own submodule, while Outliner, Tiler, Sampler, Wiper,
Delayer and the three slice blends carry `tinyxml2.{h,cpp}` as two plain
committed files.

Only tooling is genuinely shared, reached through a relative `REPO_ROOT` path
from inside each plugin's own `CMakeLists.txt`:

- `vendor/ffgl/` — Resolume's official FFGL 2.x SDK (submodule)
- `cmake/Info.plist.in` — macOS bundle plist template
- `scripts/install_dev.sh` — the symlink script

There is no unifying top-level `CMakeLists.txt` and no shared `src/`.

---

## Using the plugins

Drop the effect on a **clip or layer that covers the whole composition**. The
slice plugins mask by composition coordinates, so the effect needs to be able
to see the whole canvas. (The blends go in a Blend Mode dropdown instead; see
*Blend modes*.)

**Which wall a plugin plays.** Every instance plays the project that is open in
the Sequence Editor (switching project there switches every plugin within a
frame, or on Publish in Hold), the way Hybrid Constructs' Chaser follows its
app. There is no Project control on the panel any more: it is still there,
hidden, so no other control moves in a saved composition, and whatever an older
composition stored in it is ignored. One composition cannot drive two different
walls with two different projects; put both walls' slices in one project and
use **Views** to split them.

One instance handles up to **1024 slices**; past that the rest are dropped and
the plugin says so in Resolume's log. Every pixel is tested against every
slice, so a very large wall costs real GPU time (roughly 2 ms a frame at 80
slices, 19 ms at 1024 on an M3 Pro).

Every ranged parameter shows its real value — Echoes in steps, Tile Size and
Width in pixels, Wiper's Speed in seconds — and the number on the slider is the
number the plugin uses. Counts and sizes (Echoes, Max Slices, Count, Loops,
Tile Size) are draggable sliders rather than `-`/`+` steppers.
Slices nested inside each other (concentric squares) work: the smallest one
wins inside itself, the bigger one keeps the ring around it.

### Chaser

| Parameter | |
|---|---|
| **Scaling** | `Mask` (default): the clip stays where it is and the slices cut it out. `Fill`: the whole frame is re-projected into every lit slice along the slice's own axes, keeping its aspect and cropping the overflow. `Stretch`: the same, ignoring the aspect. |
| **Pattern** | Built-in step patterns, for when you don't want to author a sequence. Anything but `Off` wins over Sequence. |
| **Sequence** | A sequence authored in the Sequence Editor. A project with none shows `All Slices`, which lights every slice — the effect is then a plain wall mask, never a black wall. |
| **Step** | Which step is active. **Animate this** — BPM Sync, Timeline, FFT, an LFO. There is no internal clock. |
| **Echoes / Sustain / Release** | How many extra steps each hit stays lit (0–8, fractional), and how it then fades out. |
| **Envelope** | The shape of that fade. `Linear` is Sustain / Release; the rest are curves drawn in the editor's Envelopes mode, and choosing one hides Sustain and Release. |

**Bumper** replaces Step with `Next` / `Previous` / `Blast` / `Blast Speed` /
`Auto Reset` / `Reset Delay` / `Fade Speed` — press-and-go rather than
animate-a-slider. Scaling, Pattern, Sequence, Echoes, Sustain, Release
and Envelope are Chaser's.

**Random** replaces Pattern/Sequence/Step with its own controls, in this
order: `View` (which part of the wall it draws from — see *Views*
under the Sequence Editor), `Scaling`, `Max Slices` (1–32 lit at once, and
never more than half the slices available), `Mode`, `Next`, `Speed`, then
Chaser's `Echoes` / `Sustain` / `Release` / `Envelope`. In `Auto` mode it
reshuffles every Speed interval and `Next` forces one early (map it to a beat
to land selections on it); in `Manual` it changes only on `Next`, and Speed is
then each selection's fade length.

**Outliner** takes Chaser's sequence controls (with a `View` first, no
Scaling and no Envelope) and adds the stroke itself. `Mode` picks how wide it
is: `Pixel` uses `Width` (0–64 px, the same on every slice); `Filled` uses
`Fill` (0–1, default 1), the fraction of the way to each slice's centre, so one
setting fills a thin strip and a big panel alike — at 1 every slice is solid.
The control that doesn't apply is hidden. Then `Color`, `Feather`, `Glow`,
`2nd Edge`, `Inner Color`/`Inner Opacity`, the animated line running around
each perimeter (`Animate`, `Phase`, `Speed`, `Fan`, `Randomise`, `Length`,
`Count`, `Odd/Even`, `Flip Direction`), `Show Original`, and the shared effects
(`Effect`, `Symmetry`, `Effect Color 1`/`2`, `Effect Cycles`, `Effect Speed`).
Which way the line runs on each slice can be set in the editor's Directions
mode; slices left on Auto keep the built-in rule.

**Tiler** takes the same sequence controls as Outliner (with `View`) and lays a
grid of tiles inside each lit slice. `Tile Size` (1–128) is the tile's size
**in composition pixels**, not a count, so tiles stay square and a bigger
slice simply gets more of them. `Color` picks between the `Mode` pattern
(`Rainbow` / `Minimal` / `Texture` / `Matrix`) and sampling the clip directly;
`Matrix` is digital rain — every column of tiles shares one falling drop, and
`Randomise` knocks columns off the shared beat. `Phase` drives the animation —
animate it, as with Chaser's Step — with `Speed` as a free-running
alternative, `Length` as each tile's fade, and `Seed` / `Randomise` /
`Fan Comp` / `Mirror Slice X`/`Y` / `Mirror Comp` to scatter or mirror the
pattern. `Randomise` is the fraction of tiles knocked off the global beat — at
0 the whole wall blinks in unison, at 1 every tile runs its own phase, and in
between you get both at once. `Tile Color` tints the pattern; `Shape` /
`Radius` / `Softness` / `Edge Only` shape the tiles; `Grid Size` (0–16 px) and
`Grid Color` draw the scaffolding between them. Grid Color's alpha starts at
0, so `Grid Size` alone draws nothing until you give the grid a color. `Show
Original` keeps the clip outside the tiles.

### Sampler

Every slice in the view is lit, always — there is no sequence. To gate it by
one, put Chaser after it on the same layer.

| Parameter | |
|---|---|
| **View** | Which part of the wall, as in Random. |
| **Sample Mode** | `Center`: one sample at the slice's centre. `Average` (default): centre and four corners, a much steadier colour. `Blend`: the four corner colours blended across the slice in its own orientation, so a rotated slice gets a rotated gradient. |
| **Color Mode** | `Color`, or `Luminance` for grey. |
| **Show Original** | Off (default): black outside the slices. On: the clip there. |

### Wiper

| Parameter | |
|---|---|
| **Pattern / Sequence** | As Chaser. |
| **Step** | Auto mode only: which step is wiping. Animate it, as with Chaser. |
| **Mode** | `Auto`: Step drives the wipes. `Manual`: each `Next` wipes the next step once. The controls that don't apply in the current mode are hidden. |
| **Next** | Manual only: start the next step's wipe now. Wipes overlap freely. |
| **Speed** | Manual only: how long one wipe takes, 0.05–5 s (bigger is slower). |
| **Length** | The band's tail as a fraction of the slice. 0 is a thin line. |
| **Overlap** | Auto only: the next step starts before this one finishes (0.5 = halfway). |
| **Loops** | Auto only: passes through the sequence per Step 0 → 1 (1–8). |
| **Envelope** | `Linear`, or an editor curve — for Wiper the curve is the band's **position** over the wipe, not an opacity: steep is fast, flat holds still. |
| **Flip Direction / Odd/Even / Swap Directions** | Reverse every slice / reverse every other **step** / swap horizontal and vertical. They apply on top of the per-slice directions. |
| **Show Original** | Off: black outside the slices. On: the clip there. |

Each slice wipes along its own axes. On **Auto** it wipes along its longer
side, left → right or top → bottom (a square counts as tall); the editor's
Directions mode sets any slice to Right, Down, Left, Up or a mirrored wipe
from the centre outwards. A fresh instance at Step 0 shows a black wall —
that is the instant before the band enters, not a fault.

### Delayer

| Parameter | |
|---|---|
| **Pattern / Sequence** | As Chaser. Use a sequence with several steps: with one step (or `All Slices`) nothing is delayed. |
| **Delay** | 0–16, default 1: how late the **last** step plays, in `Unit`. Earlier steps are spread evenly between live and that. The label follows the unit. |
| **Unit** | `Frames`, `Seconds` (default) or `Beats` (Resolume's BPM). |
| **Quality** | 0–100 %, default 75: resolution of the stored history. The first step is always the live input at full resolution. |
| **Reverse** | Play the sequence backwards. |
| **Auto Reset** | 1–60 min, default 1: if the layer stopped for longer than this, the old frames are thrown away rather than played. |
| **Show Original** | Off: black outside the slices and on slices in no step. On: the clip there. |

Right after it starts, delayed slices hold the oldest frame they have until
enough history has built up — a freeze, never a black flash.

### Blend modes

The three blends are **not** in the effects browser. They appear in the
**Blend Mode** dropdown of every layer and every effect, and their controls
show under that dropdown.

- **On an effect** (e.g. Colorize set to red, Blend Mode = P6 Chaser Blend):
  the lit slices take the effect's result and fade back to the untouched
  picture; outside the wall the picture is never touched.
- **On a layer**: the layer is chased in over the layers below instead of over
  black.

**The fader is the blend amount.** The layer's or effect's Opacity drives it,
doubled and capped: **50 % and 100 % are both the full blend**, and below 50 %
it fades to the untouched picture. Hybrid Constructs' instructions say to set
blends to 50 %; here the default 100 % works too.

| Blend | Controls |
|---|---|
| **P6 Chaser Blend** | Chaser's, in Chaser's order, without Scaling. |
| **P6 Bumper Blend** | Bumper's, without Scaling. |
| **P6 Random Blend** | Random's, without Scaling. Slices outside the View show the untouched picture. |

None of the blends has been checked inside Arena yet; if the chase comes out
inverted on an effect (the effect everywhere, the original only in lit
slices), report it — the two inputs are then the other way round.

### Opening older compositions

Where a control was inserted into the middle of a panel, a composition saved
before it comes back with the controls after it one or more slots out of
place, and they need setting once:

- **Random**: `View` was inserted after Project and `Mode` / `Next` before
  Speed — Scaling and Max Slices are one slot out, Speed and everything after
  three.
- **Outliner**: `View` after Project, and `Mode` / `Fill` around Width —
  Pattern to Release one slot out, Width two, Color and everything after three.
- **Tiler**: `View` after Project — everything after it one slot out.

Chaser and Bumper only gained controls at the end (Envelope), so nothing moved.

- **Every slice plugin and blend**: the **Project** control is hidden and
  ignored (see *Which wall a plugin plays*). An instance that was set to a
  project other than `Active (editor)` now plays whatever the editor has open.

### Advanced Output: the file the plugins actually read

`Preferences/AdvancedOutput.xml` collapses to a ~220-byte pointer the moment a
*named* screen setup is loaded in Arena; the real geometry moves to
`Presets/Advanced Output/<name>.xml`. Every plugin that reads slices follows
that pointer. If a plugin reports zero slices, check which file the geometry
is really in.

---

## Sequence Editor

A companion web app for authoring what the slice plugins read — sequences,
hidden slices, views, envelopes and directions — and for generating LED
**pixelmap test cards**.

### Install

```sh
cd Chaser/SequenceEditor
./install.sh
```

That installs two ways in, both thin wrappers around `chaser-editor` in that
folder — symlinks and a small compiled launcher, not copies, so editing the web
app takes effect immediately with no reinstall:

- a **`chaser` command** on your PATH
- **`~/Applications/Chaser Sequence Editor.app`** — a real Cocoa app with its
  own Dock icon, found by Spotlight

Nothing is installed outside your home folder except one `/usr/local/bin`
symlink, no `sudo` is needed, and autostart is opt-in.

Uninstall with `./install.sh --uninstall`. The editor folder itself is left
alone.

Without installing anything: double-click **`Start Sequence Editor.command`**
in that folder (the release zip's `SequenceEditor/` has it too). It runs
`server.py` in a Terminal window and opens the editor in your browser; closing
the window stops it. `python3 server.py` does the same by hand.

### Running it

```
chaser                 start (if needed) and open the editor window
chaser open            open another window
chaser serve           start the server only, without a window
chaser status          show whether it's running
chaser stop            stop the server
chaser restart         stop, then start and open
chaser autostart on    start the server automatically at login
chaser autostart off   stop starting it at login
```

Port 8765 by default; override with `CHASER_EDITOR_PORT`.

> The first launch after a rebuild can take up to a minute while macOS
> Gatekeeper assesses the freshly compiled binary. That is one-time per
> rebuild, not a hang.

### The window

The editor is drawn in Resolume Arena's own style, so it sits next to Arena as
part of it. From the top down:

- **The toolbar.** **Project** picks the wall you work on, and it is also the
  one every plugin plays; the `⋯` menu next to it holds *New project…*,
  *Rename…* and *Delete…*. **Slices from** picks
  the source and **Refresh** pulls it in — an amber *Source changed* next to it
  means the source changed since the last pull. Then **Undo / Redo**,
  **Keys** (the keyboard shortcuts), the **Monitor** (see below) and the
  **Settings** gear (*Hold edits until Publish*, see *Live / Hold* below). In
  Hold an amber chip and **Publish** appear here, and a save that failed or a
  Hold that does not hold shows as a red chip.
- Down the left, the **mode rail**, one page per job: **Sequences**, **Views**,
  **Factory**, **Directions**, **Envelopes**, **Pixelmap**.
- The wall itself, with the **View** lens, zoom and slice-name controls in its
  bottom-right corner (Envelopes shows its curve instead) and, at the top, one
  line saying what a click does right now (an empty step, an empty view, a
  project with no slices yet); the panel for the mode on the
  right; and the step bar (Sequences, Factory) or the map/export bar
  (Pixelmap) at the bottom. The step bar always names the sequence you are
  editing, with `‹` / `›` (or `↑` / `↓`) to change it, in Factory too. The step bar's lower row also names the slices the
  current step lights and the slice under the pointer (and, while you drag a
  box or a step, what letting go will do).
- **The status line** at the very bottom: `Live · Resolume plays "…"` (or what
  Hold is holding back) and when the last save landed.

### Sequence mode

![Sequence mode](docs/screenshots/editor-sequences.png)

Click **Refresh** to pull the current slices out of Advanced Output. **New** in
the Sequences panel makes an empty sequence straight away, as long as the
current one (16 steps when there is none), so every sequence of a project has
the same length and switching between them in Resolume does not jump in tempo.
Double-click a name to rename it. The `⋯` menu next to New offers the other
ways in: *New empty sequence*, *New from Factory…*, *Duplicate current*,
*Import from another project…*. Then click slices in order to build the
sequence; while a step is empty the line at the top of the wall says so.

![A new sequence: the hint says what to click](docs/screenshots/editor-new-sequence.png)
 Sequences are saved to
`ChaserSequences.json`, which is the file the plugins read. Lit slices are
drawn in mint, Arena's "on" colour, with a dark bold name; selections on the
wall are drawn white, so they never look lit.

Hand-authored sequences also store **position anchors** — where on the wall
each clicked slice was at the time — so moving slices in Arena can re-resolve
every step to the slice nearest its original place instead of chasing stale
names. Refresh offers this, and *Remap to current positions…* in the `⋯` menu
of the Sequences sidebar runs it on demand. It is
legitimately a no-op when slices only nudged and none swapped places.

The same menu has *Import from another project…*: pick a project and its
sequences, and each step is laid onto this wall by those positions (the wall's
outline normalised, so a smaller or larger wall works). Sequences without
recorded positions come over by slice name where the names match; one with no
names in common is left out, and the dialog says so per sequence before you
import. A preview draws the picked sequence on this wall, each lit slice
numbered with the first step that lights it. Names that are taken get a
number; Factory settings are not carried over. The whole import is one undo
step, and Hold holds it like any edit.

Click a slice to toggle it in the current step; **drag** across slices to set
them all to the state the first one went to (one undo step). With
**Auto-advance** ticked, a click that turns slices on moves to the next step
afterwards, adding one at the end.

**Box select:** a drag that starts on empty canvas draws a box. On release it
acts on every slice whose **centre** is inside the box (the same rule as the
Pixelmap lasso), in the current step:

| Held at release | Effect |
|---|---|
| nothing | switch each one (lit goes off, unlit comes on) |
| `⇧` | light them |
| `⌘` (`Ctrl`) | turn them off |
| `⌥` | hide them, or show them if they are all hidden already |

One box is one undo step; `Esc` cancels it mid-drag. A box that only lit
slices advances like a click does when Auto-advance is ticked.

**Zoom and pan** (both modes): pinch or `⌘`-scroll zooms at the pointer,
two-finger scroll or `Space`-drag pans, and `⌘+` / `⌘−` / `⌘0` zoom in / out /
fit. The corner controls do the same, show the zoom (100% = the whole wall
fits) and pick when slice names are drawn: **always**, **on hover** (a tag
beside the pointer) or **off** (remembered per browser). Zoom never affects an
exported pixelmap.

Each step in the step bar shows its number and a green bar for how much of the
wall it lights; an empty step is dashed, and the current one is inverted with a
marker above it, and the row below says where you are (`Step 21 / 44`).
Steps 1, 5, 9 … are downbeats: a tick above and a wider gap before them, so
the strip reads in bars of four. Only the strip of steps scrolls, so Play,
`+` (add a step) and the **Steps** field stay put on a long sequence. The
**Steps** field sets the length (1–1024): a bigger number appends empty
steps, a smaller one asks first if it would drop steps that light anything.

**Drag a step onto another** to copy its slices there (the target is
replaced, not merged). **Hold** over the target for half a second and arcs
appear: letting go then copies it to every step at that distance, all the
way to the end (or to the start, dragging left). `Esc` cancels; either way it
is one undo step. From the keyboard, `⌘C` copies the current step and `⌘V`
pastes it over the current one. The row underneath works on the current step
(move left/right, **Insert**, **Duplicate**, **Delete**) and on the whole
sequence (**Repeat**, **Ping-pong**, **Clear…**); **Keys** in the toolbar lists the shortcuts.
In the sidebar, hovering a sequence shows move up/down, duplicate and delete;
that order is the order of the plugins' Sequence dropdown.

**Play** previews the sequence. The button next to it shows the preview's tempo
and envelope and opens its settings: a BPM (default 120), 1, 2 or 4 steps per
beat, the plugin's Echoes / Sustain / Release (defaults 0 / 0.2 / 0.8) and
**Envelope** — *Linear* (Sustain / Release) or one of your envelopes, which
greys Sustain / Release out exactly as the plugins hide them. It is a preview
only: nothing in those fields is saved or sent to Resolume.

Keys in Sequence mode:

| Key | Action |
|---|---|
| `←` / `→` | previous / next step |
| `↑` / `↓` | previous / next sequence |
| `⇧←` / `⇧→` | move the current step left / right |
| `1`–`9` | jump to a step |
| `⌥→` / `⌥←` | add a step at the end / remove the last step |
| `+` or `Insert` | insert an empty step after the current one |
| `⌘D` (`Ctrl+D`) | duplicate the current step |
| `⌘C` / `⌘V` | copy the current step / paste it over the current one |
| `Delete` / `Backspace` | delete the current step |
| `Space` / `Esc` | play/stop the preview (on release; held, it pans) / stop |
| `⌘+` / `⌘−` / `⌘0` | zoom in / out / fit (both modes) |
| `⌘Z` / `⇧⌘Z` (`Ctrl+Z` / `Ctrl+Shift+Z`, `Ctrl+Y`) | undo / redo (every mode) |
| `Delete` / `Backspace` in Factory | remove the selected grid border |
| `Delete` / `Backspace` in Envelopes | remove the selected anchors |

Undo/redo also has buttons and the app's Edit menu. It covers sequences and
steps, hiding/showing slices, views, Factory settings and grids, envelopes,
creating/renaming/deleting/reordering sequences, projects and pixelmap
settings, directions and imports, at least 100 steps back. Switching project
in the dropdown clears the history. Inside a text field `⌘Z` undoes typing as
usual. In the slice list (Views page) only the eye button hides a slice; hidden
slices are struck through and marked `hidden`. Questions that delete or overwrite
something (a sequence, a view, an envelope, steps, existing PNGs) open with
**Cancel** focused, so `Enter` alone answers no.

**Monitor** (in the toolbar): how many plugin instances are
rendering in Resolume right now. Every running instance of Chaser, Bumper,
Random, Outliner, Tiler, Sampler, Wiper, Delayer, ChaserBlend, BumperBlend and
RandomBlend writes a small
status file about once a second into
`~/Documents/Resolume Arena/Preferences/ChaserStatus/`; click the count for one
line per instance (*Planet 6 Chaser #3 · HalaTivoli · Sequence 1 · step 7/16 ·
80 slices*). An instance that stopped reporting but whose Resolume is still
running is listed as *idle* (in the composition, not being rendered). An
amber *Check* stamp means an instance reads a different screen setup, or a
different number of slices, than its project in the editor — Refresh the
project or check which setup Arena has loaded. The step an instance is playing
on the open sequence is outlined on the wall and underlined in the step strip.
The Monitor only reads; it polls twice a second while the window is visible
and not at all while it is hidden.

**Live / Hold** (Settings gear → *Hold edits until Publish*; off = Live):

- **Live** (default, the setting off): every edit is written to the files the plugins play
  within a fraction of a second, and switching project repoints every plugin
  instance.
- **Hold**: edits are still saved to `ChaserProjects.json`, but
  `ChaserSequences.json` is left as it is, and switching project repoints
  nothing. An amber
  `HOLD · edits held` chip and a **Publish** button appear in the toolbar
  (Publish lights up when something is held back), and the status line names
  the project Resolume is playing. **Publish** writes them all; turning the
  setting off asks whether to publish and go Live or keep holding. The mode is stored in `ChaserProjects.json` and survives a
  relaunch.

If a save fails, a red `Not saved` chip appears in the toolbar and stays
until a save succeeds again, and the editor retries by itself once the server
answers.

### Views

![Views page](docs/screenshots/editor-views.png)

A view is a named set of slices: the left wing, the pillars, the frame. Views
have their own page on the mode rail. The list on top always starts with
**All**, then your own views; **New** makes one (starting with every slice
visible in All), double-click renames it, and the `⋯` menu duplicates, moves
or deletes the selected one. Below it are the slices of the selected view,
with a sentence saying what the eye means there:

- In **All**, a closed eye **hides the slice from every plugin**: it is never
  lit and drops out of the hit test, so a slice underneath it becomes
  reachable (stored as `hiddenSlices`).
- In **your own view**, an open eye means the slice **belongs to the view**.
  Plugins with a **View** control (Random, Outliner, Tiler, Sampler and P6
  Random Blend) set to that view use only those slices.

On this page the wall shows the selected view lit and everything outside it
dashed. **Click a slice** to add it to the view or take it out (in All: hide or
show it); a **box** dragged on empty space does the same for every slice whose
centre it holds, as a group. Hiding never changes a sequence. A slice that
appears with a Refresh is visible in All and in no view of your own until you
add it.

When the wall has several Advanced Output screens, the slice list is grouped
by screen, and the eye on a screen's row adds or removes all of its slices at
once.

**A view as your working area.** On the Sequences and Factory pages the
**View** picker in the wall's corner chooses the view you work in. Slices
outside it are not drawn at all and the wall zooms to the view's slices, so
screens you never sequence (say two screens that only carry a live feed) are
simply gone while you build chases. The editor remembers the working view per
project. It is only how you look at the wall: it changes nothing in Resolume,
and editing a different view on the Views page does not change it. To keep
those screens away from the plugins too, hide them in **All** instead. A sequence that lights slices the current view leaves out is marked with
an eye-off pictogram and a count in the Sequences list, and the step readout
names them. Plugins remember a view by name: renaming or deleting one makes
those instances fall back to **All**.

### Factory mode

![Factory mode](docs/screenshots/editor-factory.png)

Generates the current sequence (the one named in the step bar) from a grid laid over the wall. The visible
slices of the current view are clustered into rows and columns by their centre
points; **drag** a border to move it, click one and press `Delete` to remove
it, `⌥`-drag a border to pull out a copy, or `⌥`-drag on the wall to draw a new
one (drag down for a column border, across for a row border). **Reset grid**
clusters again.

| Setting | Effect |
|---|---|
| **Direction** | *Horizontal* (one slice per step, row by row), *Vertical* (column by column), *Row* / *Column* (a whole row / column per step), *Random* (every slice once, in random order), *Centre out* |
| **Block** | how many slices (or rows / columns) light together per step |
| **Modulo** | off, or N: the sequence gets exactly N steps and the slice at position i lands in step i mod N (2 = odd / even) |
| **Flip X / Y** *(More)* | start from the other side and run backwards (for Centre out: outside in) |
| **Mirror X / Y** *(More)* | also light each slice's counterpart across the grid's middle |
| **Ping-pong** *(More)* | there and back, without repeating the end steps |
| **Shuffle** *(More)* | put the finished steps in random order; **Re-roll** picks another order (also for Random) |
| **Start from** | the eight built-in patterns (L-R … RND), exactly as the plugins' Pattern list plays them; changing any setting continues from there as a custom factory |

Every change regenerates the sequence at once (one undo step), and the
settings and grid are saved with that sequence. Changes you then make by hand
in Sequences are kept until you touch a Factory setting again. A sequence you
built by hand asks before the Factory replaces its steps. **New from Factory**
makes a new sequence with the current settings and grid. In this mode slices
are labelled with the numbers of the steps that light them, and Play works as
in Sequences.

The settings marked *(More)* sit under **More**, which shows how many of them
are on even while it is closed.

### Directions mode

Sets, per slice, which way **Wiper** wipes and which way **Outliner**'s line
runs. Pick the plugin at the top of the panel; the wall then shows that
plugin's direction on every slice, drawn in the slice's own orientation (a
rotated slice wipes along its own sides). Solid arrows are set here; dashed
ones are **Auto**, drawn as the plugin works it out:

| Plugin | Values | Auto |
|---|---|---|
| Wiper | Auto, Right, Down, Left, Up, Mirror horizontal, Mirror vertical | along the slice's longer side, left → right or top → bottom (a square counts as tall) |
| Outliner | Auto, Clockwise, Counter-clockwise, Mirrored | clockwise right of the wall's centre, counter-clockwise left of it, mirrored on it; the dot is the corner the line starts from |

**Click** a slice to step it to the next value. `⇧`-click, a **box** drag on
empty wall, or the rows of the slice list select; clicking a selected slice
moves the whole selection on together, and the buttons in the panel set the
selection to one value (*Both plugins to Auto* resets it). **Right-click** a
slice for a menu with every value of both plugins. `⌘A` selects all, `Esc`
clears. The plugins' own Swap / Flip / Odd-Even still apply on top.

Directions belong to the slice name: the same in every view, kept through a
Refresh, and written into every plugin file as `"directions"` (only the slices
not on Auto; no key at all when every slice is on Auto). Hold holds them, undo
covers them.

### Envelopes mode

Draws how a hit fades over its final step, after any Echoes hold. Envelopes are
shared by every project. The list on the right has **New**, and on hover move
up/down, duplicate and delete; double-click a name to rename it. Four starters
(*Linear fall*, *Punch*, *Slow fade*, *Double flash*) are there until you
delete them.

On the graph: **double-click** the line to add an anchor, double-click an
anchor to delete it; drag anchors and their handles (`⇧` keeps to one axis,
anchors snap to a 0.05 grid unless `⌘`/`Ctrl` is held, `⌥` on a handle breaks
the tangent); drag on empty space to select several anchors; **right-click** a
segment and choose *Make linear*. The first and last anchors stay at the start
and end of the step. **Time** and **Level** type the selected anchor's position.

Each curve is written into every plugin file as 256 opacity samples
(`"envelopes"`), and Chaser, Bumper, Random, Wiper and the three slice blends
offer them in their **Envelope** dropdown after *Linear* (Wiper reads the curve
as the band's position rather than its opacity). They remember a curve by name: renaming or deleting
one makes those instances fall back to Linear. Hold holds envelope edits like
any other.

### Pixelmap mode

Draws every slice as an LED test card and exports the lot as a PNG, for Input
(composition-sized) or Output (one file per screen). Files go to
`~/Documents/Resolume Arena/Pixelmaps` unless you set another folder.

![Pixelmap mode, drawing only the view without the live-feed screens](docs/screenshots/editor-pixelmap.png)

**View** next to the Map choice picks which slices go on the map: **All**, or
one of the project's views. Screens that overlap on the composition (a live
feed laid over the wall, say) then stop landing on top of each other: make a
view without them and export that. A view's files carry its name
(`Demo wall - Chases - Input.png`), so they never overwrite the All export, and
in Output a screen with no slice in the view gets no file. The choice is saved
with the project; with **All** the export is exactly what it always was.

The inspector on the right has two tabs. **Slices** edits the selection —
click, ⇧-click, or drag a lasso on the canvas (`Esc` deselects) — or, with
nothing selected, the **defaults** every slice inherits; its heading always
says which. **Project** holds the map-wide title block and background. Groups
fold open and shut (a closed group still says how many of its values are
changed), and `ⓘ` on a group explains it. A slice only stores the values that
differ from the defaults, and the reset arrow next to a row appears exactly
when that row has its own value and clears it.

The bar at the bottom picks the **Map** (Input or Output, plus the **Screen**
when the output has several), shows where PNGs are saved, and has **Change
folder…** and **Export PNG**. Export first lists every file it will write —
name, size in pixels, and whether it is **new** or **overwrites** a file
already in the folder — with an option to **add a version number** (`-v2`,
`-v3`, … the next number free for every file in the export). Its button says
what it will do: **Export**, or **Overwrite** when files are already there.
Afterwards it says `Saved N PNGs to <folder>`. Views do not apply here: a
pixelmap always draws every slice that is not hidden in All.

A few things worth knowing, because they are not what the numbers look like:

- **Panel width / height px is one panel in pixels**, not a count of panels.
- **Panel grid → Fit to Slice** (the default) treats the panel size as a *target*,
  takes the nearest whole number of panels and divides the slice by it, so no
  cell is a clipped sliver. `Exact Pixels` keeps the size and leaves the
  offcut.
- **Sizes are percentages of the slice's shorter side**, not pixels, so one
  setting is right across a wall of differently sized slices.
- **Everything sharing a position stacks** into one block instead of piling up.
  At a centre position the **logo owns the anchor** — it sits on the slice's
  centre and does not move as labels are switched on and off.
- **Auto colour per slice** spreads Color A's hue evenly across the slices, so each card
  is identifiable by colour alone from a distance.
- **Circle** is inscribed in the slice and so is stretched with it. **Inner
  circle** stays a true circle — which is the one that tells you the output is
  being stretched.
- **Power and weight are per m² of LED**, the way panel datasheets quote them.

Drag a `.png`/`.jpg` anywhere on the window to set it as the logo, or use the
folder button on the *Logo file* row. Logos live in one shared `ChaserAssets/` folder, so the default
logo applies to every project.

The editor's own look (Resolume Arena's palette, mint for "on", Noto Sans)
is described in `Chaser/CLAUDE.md` → *Editor design system*; `Chaser/SequenceEditor/PRODUCT.md` and `DESIGN.md` hold the brief it
was designed against.

---

## Repository layout

```
Chaser/  Bumper/  Random/  Outliner/  Tiler/               eleven standalone
Sampler/ Wiper/   Delayer/                                 projects, each
ChaserBlend/ BumperBlend/ RandomBlend/                     self-contained
  src/  shaders/  CMakeLists.txt  CLAUDE.md
Wiper/tools/  Delayer/tools/                               offscreen test suites
Chaser/SequenceEditor/                                     the companion web app
vendor/ffgl/                                               FFGL SDK (submodule)
cmake/Info.plist.in   scripts/install_dev.sh               shared tooling
tools/bench_slices/  tools/bundle_smoke/                   bench, bundle check
scripts/make_release.sh   release/                         release build, zip docs
```

Each plugin folder has its own `CLAUDE.md` with the reasoning behind its
implementation — including the traps that cost real time to find. `Chaser/CLAUDE.md`
is the longest and covers the Sequence Editor and pixelmap in detail;
`ChaserBlend/CLAUDE.md` covers how Resolume treats a blend-mode plugin.
