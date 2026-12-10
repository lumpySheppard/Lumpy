# EriksTV (datamosh OpenFX plugin for DaVinci Resolve)

A datamosh effect you can apply like any other Resolve effect. It simulates
what happens when you delete an I-frame from compressed video: the next shot's
motion vectors keep pushing the previous shot's pixels around.

Resolve hands plugins fully decoded frames, so the plugin can't edit the
codec's real motion vectors. Instead it rebuilds them the way an encoder
does, with block matching on 8, 16 or 32 px macroblocks, then decodes them
onto the wrong picture. You get the same blocky drag and the new shot's edges
bleeding through, without leaving Resolve.

## Install (macOS)

1. Get the `EriksTV-macOS` artifact from the latest **OFX plugins** run in
   GitHub Actions and unzip it.
2. Run `bash install-macos.sh` in that folder. It copies
   `EriksTV.ofx.bundle` to `/Library/OFX/Plugins` and clears the macOS
   download quarantine.
3. Restart Resolve. The effect is in **Effects → OpenFX → Lumpy → EriksTV**.

It's a universal binary (Apple silicon and Intel) for macOS 11 or later, and
works in Resolve and Resolve Studio.

## Use

**Classic mosh across a cut (Drag mode):**

1. Put both shots in a **compound clip**, or apply the effect to the
   second shot.
   - The effect needs the frame *before* the cut. On the second shot alone,
     that frame doesn't exist, so the mosh starts from the shot's own first
     frame instead.
   - A compound clip (or a pre-rendered clip) gives the classic look of
     shot A dragged by shot B.
2. Drop **EriksTV** on it.
3. Park the playhead on the **first frame of the new shot** and press
   **Start Mosh Here**. That frame is the "deleted I-frame": it keeps
   showing the last frame of shot A.
4. Play. Shot B's motion smears shot A until **Mosh Length** runs out, then
   the picture snaps clean, like a fresh I-frame.

**Bloom mode** freezes the frame at Mosh Start and re-applies its motion
over and over, like a duplicated P-frame. Pixels stream out in the
direction things were moving.

**Looks.** Pick one from **Look** and press **Apply Look** to set every
Motion, Time, Block and Colour control at once, then tweak from there.
Your placement settings (Mode, Mosh Start, Length, Re-mosh Every, Seed) and
Mix are left alone.

| Look | What it's for |
| --- | --- |
| Classic Drag | The plain mosh: resets all glitches to off |
| Film Melt | Small mixed blocks, drips and drifting colour blotches; the painterly melt |
| Game Tear | Raw Blocks motion, big mixed blocks, flat colour tiles, vertical bars, saturated colour |
| Stutter & Jump | Motion repeats, freezes, jumps back and forward, reverses |
| Colour Riot | Hue and saturation build up, colour slides off shapes, colour errors |
| Liquid Smear | Smooth, over-driven smear with colour sliding |

### Controls

**Top level**

| Control | What it does |
| --- | --- |
| Mode | Drag (drop I-frame) or Bloom (repeat P-frame) |
| Look / Apply Look | Presets, see above |
| Mosh Start Frame / Start Mosh Here | Where the mosh begins |
| Mosh Length | Frames until the picture cleans up |
| Re-mosh Every | 0 = mosh once. Otherwise the mosh restarts every N frames from Mosh Start: it cleans up, then breaks again |
| Seed | Changes the random pattern of every glitch; the same seed always gives the same result |
| Mosh Resolution | Full, Half or Quarter: the size the mosh is worked out at. Half and Quarter are faster and use less memory and disk; the mosh is stretched back up, so it is a little softer. Only the mosh changes: frames outside it, and the original under Mix, stay full size. See "4K, and when it's slow" |
| Mix | Blend with the original (this is the only animatable control) |

**Motion**

| Control | What it does |
| --- | --- |
| Motion | **Codec (flowing)**: motion is found the way a video encoder finds it, to a quarter of a pixel, and blocks that can't tell where they went (a wall, the sky) go with their neighbours. The held picture moves as one piece and flows like paint as the new shot pushes it around. **Raw Blocks (crunchy)**: whole-pixel motion, every block for itself, so the picture tears into blocks. This was the only motion before 1.5 |
| Block Size | Base macroblock size: 4, 8, 16, 32 or 64 px |
| Block Variety | 0 = all blocks the same size. Higher values mix 4–64 px blocks like a real encoder: small on detail, big on flat areas, plus some randomness |
| Search Range | How far to look for motion (px). Raise it for fast motion; it costs render time |
| Motion Scale | Over-drive (>1) or slow (<1) the smear |
| Residual Bleed | How much the new shot breaks through. 0 = the old picture is only pushed around by the new shot's motion; 1 = what a real decoder does: the new shot's changes pile up in the old picture until it takes over |
| Heal | Per-frame blend back toward the real picture, so the mosh resolves gradually |
| Smooth Vectors | Liquid smear instead of macroblock tearing |

**Time Glitches** (Drag mode)

Each chance is per frame. Events last a random number of frames up to
Event Length, and jumps go up to Jump Distance.

| Control | What it does |
| --- | --- |
| Repeat | The same frame's motion is applied again for a few frames, so the smear lurches and blooms |
| Freeze | The picture holds still for a few frames (a repeated frame) |
| Jump Back | The motion jumps back in time and replays |
| Jump Forward | The motion skips ahead in one big lurch |
| Reverse | The motion runs backwards for a few frames |
| Rhythm (every N frames) | Events can only start every N frames from Mosh Start. Set a chance to 1 to hit every beat |

**Block Glitches** (each value is the share of blocks affected; Glitch Hold
is how long each glitch lasts)

| Control | What it does |
| --- | --- |
| Stuck | Blocks stop updating and hang in place |
| Scatter | Blocks grab pixels from a random place |
| Drip | Blocks smear their top row downward into vertical streaks |
| Flatten | Blocks collapse to one flat colour |

**Colour**

| Control | What it does |
| --- | --- |
| Chroma Drift | Colour moves further than brightness, so colour slides off shapes |
| Colour Bleed | Boosts the colour in the residual, so wrong colours pile up |
| Saturation Build | Saturation grows every frame |
| Hue Drift | Degrees the hue turns every frame |
| Colour Errors / Error Strength | Blotches of wrong colour land, then get dragged along by the motion (damaged DC data in a real codec) |

Everything random depends only on the seed, the frame number and the
block's position. Scrubbing, re-rendering and playing straight through
therefore always give identical frames. The exception is proxy or
reduced-resolution playback: blocks sit in different places at a lower
resolution, so the glitch pattern differs from the full-resolution render.

### Performance

- Each frame of a mosh depends on every frame before it, back to Mosh Start
  (or the latest restart, with Re-mosh Every).
- Playing forward is cheap: the plugin caches its last results, so each new
  frame costs one more step, about 50 ms at 1080p on top of the normal
  render (measured on a 4-core Linux machine). Block Variety and the colour
  controls add a little more, and Codec motion costs about half as much
  again as Raw Blocks.
- Jumping into the middle of a long mosh cold has to replay it from the
  start. Use Render Cache or render-in-place once you're happy with it.
- Proxy and reduced-resolution playback work: block size and search range
  scale with the render resolution.

## If the mosh starts late or doesn't hold the old shot

Set **Mosh Start Frame** on the **first frame of the new shot** (park
there and press Start Mosh Here). That frame shows the last frame of the
old shot, held; the new shot's motion then breaks through it.

The plugin needs the frame before Mosh Start, and each frame's
predecessor. Not every host hands those over reliably: Resolve, for a
compound clip, can withhold them for a while after a cut inside it. So the
plugin also remembers the frames it has been given, and when played or
rendered in order it no longer depends on the host for them. Jumping
straight into the middle of a mosh still does.

### Parking inside a mosh

A frame in the middle of a mosh is the result of every frame since Mosh
Start. Played from before the mosh, the plugin builds it step by step. If
you park inside a mosh that hasn't been played, it has to rebuild all of
that at once, and it can only do so if the host hands over every frame
since Mosh Start. Resolve doesn't always, and then only part of the damage
is there.

So the plugin keeps each finished mosh frame in a temporary file. **Once a
mosh has played through, every frame in it looks the same however you get
to it.** If a mosh looks different when you park in it, play it once from
before Mosh Start. Changing a setting starts a new mosh, which needs
playing through again.

The file is removed when the effect goes or the host quits. It can use up
to a quarter of the free space where temporary files go, between 1 and
8 GB, shared by every copy of the effect (a 1080p frame is 33 MB, so 4 GB
holds about 120 frames). Set `ERIKSTV_DISK_MB` before starting Resolve to
change that; 0 turns it off.

**Re-mosh Every** restarts the mosh every that many frames after Mosh
Start: the picture cleans up to the current shot, then breaks again. After
a restart the current shot is being moshed by its own motion, which looks
quite different from the old shot being dragged. Set it to 0 for one mosh
that holds the old shot all the way.

**Show Diagnostics** prints what the plugin did at the current frame: the
frame number the host gave it, Mosh Start, where the held frame came from
(from the host, remembered, or missing) and how many of the other frames it
asked for the host supplied.

## 4K, and when it's slow

A mosh frame is built from the one before it, so the cost is per frame and
grows with the size of the picture. Measured in the test host on a 4-core
machine, one step of a mosh costs about 130 ms at 1080p and about 540 ms at
UHD (4K), of which 230 ms is the host handing over two source frames.
Resolve's own cost for those frames comes on top.

- **Parking deep in a mosh for the first time, or changing a control
  there,** rebuilds the mosh from Mosh Start: every step, one after
  another, before the frame shows. 48 frames in at 4K that is around 20
  seconds, and Resolve waits for it. Playing through from before Mosh Start
  costs one step per frame instead, and frames you have already seen come
  back from the disk store.
- **Mosh Resolution: Half or Quarter.** The mosh is worked out on a smaller
  copy of each frame and stretched back up; everything else stays full
  size. Block size and search range shrink with it, so the blocks look the
  same size. Half is a little softer than Full, Quarter softer again, and
  the blocks fall in slightly different places, so pick it before you
  fine-tune the look. Measured on real 4K footage (an M1 Max, in the test
  host), parking 35 frames into a mosh from cold:

  | Mosh Resolution | Time to show the frame | Per step (average) |
  | --- | --- | --- |
  | Full | 2.8 s | about 80 ms |
  | Half | 1.5 s | about 45 ms |
  | Quarter | 0.8 s | about 22 ms |

  Half doesn't halve the motion search, because at 4K Full already finds
  the motion on a half-size copy; the moshing itself is nearly four times
  faster. A mosh frame kept on disk is a quarter the size at Half, a
  sixteenth at Quarter. You can leave Half on for delivery if the softness
  doesn't show, or switch back to Full for the final render.
- **Work at half resolution, deliver at full.** In Resolve: Playback >
  Timeline Proxy Resolution > Half (or Quarter). The plugin gets a half-size
  picture and does a quarter of the work (measured: 134 ms a step instead
  of 539); block size and search range scale with it, so the mosh looks
  much the same. The final render runs at full resolution. It is slow, but
  it plays straight through, so every frame costs one step.
- **Find the look on a short mosh.** Mosh Length is how many steps a jump
  to the end costs.
- From 1.7, pictures bigger than HD have their motion found on a half-size
  copy (the same blocks, vectors to the half pixel instead of the quarter).
  The mosh itself is still built at full size.
- From 1.9, finished frames are written to the disk store while the next
  one is being built, instead of before it. Playing through a mosh at 4K
  and Full, a frame took 166 ms in 1.8 and takes 107 ms now (on an M1 Max,
  in the test host); the picture is exactly the same. In Resolve, Full had
  played at about 18 fps on 4K footage, with saving most of each frame.

**Show Diagnostics** prints a TIME line: how long the frame took and where
it went (frames from the host, motion, mosh, saving to disk, loading from
it), and the size the mosh was worked out at: "(1/2)" or "(1/4)" after it
means Mosh Resolution is Half or Quarter.

## Memory

The effect remembers recent results so playing forward only costs one step
per frame. All the copies of the effect in a project share one memory
budget for that: a twenty-fourth of the machine's memory, between 160 MB
and 640 MB (before 1.6: a sixteenth, 256 MB to 1 GB). When it fills up,
clips that aren't playing give up their caches first. Nothing is lost: a
dropped result is simply worked out again when you come back to that clip.

What 1.6 changed, with the picture bit for bit the same:

- Source frames are read where the host has them instead of being copied
  (up to about seven are open at once during a render).
- Each step builds the new picture in one spare frame instead of three.
- Results already saved to the disk store leave memory, apart from the
  newest; motion fields are kept packed.
- A clip with the effect now holds about 100 MB at 1080p between renders,
  down from 165-210 MB, and a frame takes roughly 25-40% less time
  (85-120 ms at 1080p, 490 ms at UHD, in the test host on a 4-core
  machine; UHD was 1000 ms).

To change the budget, set the environment variable `ERIKSTV_CACHE_MB`
(in MB) before starting Resolve.

## Build

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

- On macOS this builds `build/EriksTV.ofx.bundle` (universal). To install
  your own build, copy that bundle to `/Library/OFX/Plugins`.
- CI (`.github/workflows/ofx-plugins.yml`) builds and tests on macOS and
  Linux, ad-hoc signs the bundle and uploads it.

### What's here

- `src/MoshEngine.*`: the mosh itself (block-matching motion estimation,
  motion-compensated prediction, drag/bloom steps). Doesn't depend on OFX.
- `src/DataMoshPlugin.cpp`: the OFX glue (parameters, frame fetching,
  caching), using the plain OFX C API.
- `../ofx-testhost/minihost.cpp` (shared with the other plugins): a tiny OFX
  host. CTest uses it to load the built plugin, render synthetic two-shot footage in both modes, with every glitch on and
  with a Look applied, and check that out-of-order rendering (scrubbing)
  matches playing straight through.
- `tools/motion_check`: checks that Codec motion follows a 2.5-pixel slide
  to within a quarter pixel everywhere, a flat patch included, with and
  without Block Variety (and that Raw Blocks doesn't).
- `tools/resize_check`: checks the shrinking and stretching behind Mosh
  Resolution: averages, no NaN let through, and nothing shifted.
- `tools/mosh_cli`: runs the engine on raw video piped through ffmpeg, for
  previewing settings outside Resolve:

  ```
  ffmpeg -i in.mov -f rawvideo -pix_fmt rgb24 - |
    build/mosh_cli 1920 1080 --start 48 --length 60 --residual 0.3 --variety 0.6 --streak 0.05 |
    ffmpeg -f rawvideo -pix_fmt rgb24 -s 1920x1080 -r 24 -i - -pix_fmt yuv420p out.mp4
  ```

- `../third_party/openfx/include` (shared): OpenFX 1.5.1 headers (BSD-3-Clause,
  see `third_party/openfx/LICENSE.md`).
