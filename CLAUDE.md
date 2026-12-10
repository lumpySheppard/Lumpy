# Lumpy: OpenFX plugins for DaVinci Resolve (macOS)

Three plugins, each in its own folder with its own CMake project, README and
tests. All are plain OFX C API, C++17, no dependencies beyond the vendored
OpenFX headers in `third_party/openfx`.

| Folder | Plugin | What it is |
| --- | --- | --- |
| `datamosh-ofx/` | EriksTV | Datamosh (Drag / Bloom), codec-style motion |
| `filmflash-ofx/` | FilmFlash | Film run-out flash, Hand Crank, Timing Shift |
| `gateflare-ofx/` | GateFlare | Film-gate edge flare |

- `src/*Engine.*` is the image work (no OFX in it); `src/*Plugin.cpp` is the
  OFX glue (parameters, fetching frames, caches).
- `ofx-testhost/minihost.cpp` is a small OFX host shared by all three; the
  tests load the built plugin through it. `shared/Encodings.h` is shared too.
- Each README documents every control. Keep it in step with the code.

## Build, test, install (on the Mac)

Needs Xcode Command Line Tools (`xcode-select --install`) and CMake
(`brew install cmake`).

```
cd filmflash-ofx            # or datamosh-ofx, gateflare-ofx
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Install the build into Resolve (quit Resolve first, restart it after):

```
B=build/FilmFlash.ofx.bundle          # EriksTV.ofx.bundle, GateFlare.ofx.bundle
codesign --force --sign - --timestamp=none "$B"
sudo rm -rf "/Library/OFX/Plugins/$(basename "$B")"
sudo ditto "$B" "/Library/OFX/Plugins/$(basename "$B")"
```

The effects appear under OpenFX > Lumpy. CI (`.github/workflows/ofx-plugins.yml`)
builds universal binaries and uploads one artifact per plugin; a newer push
cancels a run still in progress.

Useful when something goes wrong in Resolve:
- Crash reports: `~/Library/Logs/DiagnosticReports/` (files starting `Resolve`).
- Resolve's logs: `~/Library/Application Support/Blackmagic Design/DaVinci Resolve/logs/`.
- Each plugin has a **Show Diagnostics** control that prints what it is doing
  on the picture (EriksTV includes a timing line).
- Timing traces outside a host: `ERIKSTV_LOG=1`, `FILMFLASH_LOG=1` with minihost.

## Rules for changes

- Bump the version in both places: the plugin's `CMakeLists.txt`
  (`project(... VERSION x.y.0)`) and its `*Plugin.cpp`.
- Every behaviour change gets a test in that plugin's `CMakeLists.txt` (or a
  small tool under `tools/`). Never weaken, skip or delete a test to get green.
- Run the suite with both the default compiler and clang, no new warnings.
- Performance work must show before/after numbers from real runs, and say
  whether the picture is unchanged (bit-identical where that was the claim).
- A NaN or infinite pixel must never crash a render or spread in the output.
- Comments say why, in plain language. READMEs are written for the user, not
  for programmers.

## What the owner cares about

- Subtle, natural film behaviour over effects that look digital. Highlights
  should read as unclipped film glow; nothing should look like a stock VFX
  lens flare or a soft blob.
- Things should have life: movement, shimmer, variation frame to frame.
- Controls in real units with plain names (frames per second, frames,
  percent of the frame), a reset where a group has many, presets for looks.
- Show the result on their own footage, with a before/after or a comparison
  against the reference they sent. Reference images are context for the
  character of a look, not something to copy literally.
- Resolve must stay responsive: memory and time per frame matter, especially
  at 4K.

## State at hand-over

- EriksTV 1.9, FilmFlash 1.12, GateFlare 1.17. All tests pass on macOS and
  Linux in CI. Almost nothing has been confirmed inside Resolve by anyone but
  the owner; treat reports from Resolve as the ground truth.
- EriksTV at 4K is slow in Resolve (reported as freezing). Known causes:
  parking deep in a mosh rebuilds every step from Mosh Start; each step at
  UHD costs about half a second in the test host (4-core). 1.8 adds Mosh
  Resolution (Full / Half / Quarter): on real 4K footage on an M1 Max a cold
  park 35 frames in goes 2.8 s / 1.5 s / 0.8 s. Tried in Resolve 21 on the
  owner's 4K timeline (1.8): parking 40 frames in took 4.5 s Full, 2.3 s
  Half, 2.2 s Quarter; about 2 s of that is Resolve handing over source
  frames, which Mosh Resolution can't reduce. Playback was 18.6 fps at Full
  (saving each frame to disk was most of it) and 24 fps at Half. 1.9 saves
  in the background: Full playback 166 -> 107 ms a frame in the test host,
  picture identical. Not yet re-checked in Resolve.
- Building on this Mac: the Command Line Tools' own C++ header folder is a
  near-empty leftover, so clang can't find <algorithm>. Until they are
  reinstalled, configure with
  `-DCMAKE_CXX_FLAGS="-nostdinc++ -isystem $(xcrun --show-sdk-path)/usr/include/c++/v1"`.
- FilmFlash Hand Crank plays at about 11 fps on the owner's machine: every
  frame is an in-between picture made by following motion between two
  source frames. Measured in Resolve 21 at 4K (1.12's TIME line): 9.5 fps,
  85-170 ms a frame, all of it FilmFlash's own work (Resolve hands over the
  frames in 0 ms). Profile in the test host: film look ~1/3, in-between
  picture ~1/4, linear conversion ~1/10. Taking frames in with one pass
  instead of three gained nothing (tried, reverted). A Metal (GPU) port is
  planned, phase 0 first: check Resolve hands other-time frames over as
  Metal buffers. No Metal compiler here (no Xcode): build shaders from
  source at run time.
- The owner's Hand Crank references (two screen recordings, 24 fps) flicker
  in sudden 1-2 frame jolts of 1-4 stops, 2.5-5 a second, with the action
  leaping on the bright frames; FilmFlash's crank only drifts ~0.5 stop.
- Offered, not built: a "write log" option in each plugin.
