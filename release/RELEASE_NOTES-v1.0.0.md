# Planet 6 Advanced Output plugins @VERSION@

First packaged release: eleven FFGL 2.x plugins for **Resolume Arena on macOS**
that read the Advanced Output slices, plus the **Sequence Editor**. Download
`P6-AdvancedOutput-@VERSION@-macOS.zip`, quit Arena, unzip and double-click
`Install.command`: it copies the plugins into
`~/Documents/Resolume Arena/Extra Effects`, the folder Arena scans. Details,
manual install and uninstall are in `INSTALL.txt` inside the zip.

## What's inside

| In Arena | What it does |
|---|---|
| **Planet 6 Chaser** | Gates each slice's opacity by a step sequence; Step is driven by BPM Sync, Timeline or FFT. |
| **Planet 6 Bumper** | Chaser with a percussive transport: Next, Previous, Blast, Auto Reset. |
| **Planet 6 Random** | Lights a random subset of slices, reshuffled on a timer or on Next. |
| **Planet 6 Outline** (Outliner) | Strokes an outline inside each slice, with optional lines running around each perimeter. |
| **Planet 6 Delayer** | Turns the step index into a time offset, so a clip rolls across the wall as a wave. |
| **Planet 6 Wiper** | Sweeps a gradient band across each step's slices along each slice's own axes. |
| **Planet 6 Tiler** | Fills each slice with a grid of animated tiles (rainbow, tint, digital rain or the clip). |
| **Planet 6 Sampler** | Fills each slice with the colour sampled from the picture under it. |
| **P6 Chaser Blend** | Chaser as a blend mode: an effect's result or a layer is chased in over the untouched picture. |
| **P6 Bumper Blend** | Bumper as a blend mode. |
| **P6 Random Blend** | Random as a blend mode. |

**Sequence Editor** (`SequenceEditor/`, start it with
`Start Sequence Editor.command`): a local web app (Python 3 standard library)
that shows your real wall and builds sequences, views, envelopes and per-slice
directions by clicking slices, and exports LED pixelmap test cards.
The plugins only read the file it writes, so it does not have to run during a
show.

## Requirements

- macOS 11 or newer, Apple Silicon or Intel (universal arm64 + x86_64 bundles)
- Resolume Arena 7 with Advanced Output (Avenue has no Advanced Output)
- Python 3.9+ for the Sequence Editor (Xcode Command Line Tools:
  `xcode-select --install`, or python.org / Homebrew)

## Highlights of this release

- **Slice lookup through a grid.** Each pixel now tests only the slices that
  can reach its cell instead of every slice. Wall time per frame, M3 Pro:
  - 4K, 200 slices: **8.3-17.4 ms -> 0.74-1.35 ms** across the eleven plugins
  - 1080p, 200 slices: **~4.4 ms -> ~0.3 ms**
  - wide wall 7680x2160, 400 slices (Chaser): **65 ms -> 1.4 ms**
  - output is bit-identical to before (checked pixel for pixel, 8-bit and
    float, edge-case walls, several host GL states)
- **Hiding every slice gives a black wall** in all eleven plugins, instead of
  passing the whole clip through.
- **Loud fallbacks.** A missing Advanced Output preset, an unreadable or
  invalid screen setup, sequence or directions file is now named in Arena's
  log instead of showing up as "0 slices"; a missing preset is picked up as
  soon as it appears.
- **The editor never overwrites a corrupt or foreign projects file.** A
  corrupt `ChaserProjects.json` is kept as `.corrupt-<time>`, an unreadable
  one is left alone, and a session that started without a readable file
  refuses to save over a real file that appeared meanwhile.
- **SliceEdge removed.** The legacy plugin is gone; its effects live on in
  Outliner. Its ID `SLED` is retired.

## Known limits

- **Not notarized.** The bundles are ad-hoc signed only, so macOS blocks them
  until the download quarantine is removed. `Install.command` does that; it
  is not signed either, so macOS may ask you to allow it once (System
  Settings > Privacy & Security > Open Anyway; on macOS 14 and older also
  right-click > Open). Manual
  install: `xattr -dr com.apple.quarantine` on the unzipped folder, see
  `INSTALL.txt`.
- The three blend modes have not yet been checked inside Arena; if a chase
  comes out inverted on an effect, please report it.
- Effects loaded in a composition saved with older development builds may
  need a few controls set once (see the README, "Opening older
  compositions").
- Building from source: see the README, "Build from source and develop".
