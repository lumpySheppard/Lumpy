# Film Exposure (OpenFX effect and transition for DaVinci Resolve)

Three film-camera effects in one, sharing one film look (it used to be
called FilmFlash):

- **Film Flash.** The exposure flash of a camera running down to a stop
  and back up to speed, as a transition you drop on a cut or an effect on
  each side of it, with the action speeding up into the flash.
- **Hand Crank.** A camera turned by hand: its speed swings, catches and
  holds. The slower it runs, the brighter, faster and more blurred the
  picture.
- **Shutter Sync.** The shutter out of step with the film, so lights
  streak up or down the frame. It can **follow** the flash or the crank:
  the slower the camera (the brighter the frame), the further out of sync
  and the longer the streaks.

Each has its own group in the Inspector: **Film Flash**, **Hand Crank**
and **Shutter Sync**. Below them are what they share: **Motion Blur** (the
longer exposures of a slow camera, for the flash and the crank), **Seed**,
**Show Diagnostics**, the **Film** look and **Camera & Light**. Use any
one of the effects on its own or any together. For the crank or Shutter
Sync on their own, set Film Flash's **Timing** to **Off**.

## What it imitates

A film camera's exposure time per frame is shutter angle ÷ (360 × fps). As
the motor slows at the end of a take, each frame gets more light than the
last. The extra exposure in stops is log₂(normal fps ÷ current fps): it
creeps up, then shoots off as the camera stops. On the next take the
camera gets back up to speed and the flash clears.

That light lands on a negative, not a sensor, so nothing clips:

- **Shoulder.** Each extra stop halves the distance left to white.
  Highlights slide into a creamy white and keep their detail longer than
  you'd expect, while shadows gain a true stop each time.
- **Colour.** Saturation drains as the layers converge. The layers differ
  in speed, so the flash drifts warm (Colour Shift).
- **Stray light.** It fogs the base, giving a milky, orange lift in the
  shadows (Base Fog). It also halates, a red glow around bright areas
  (Halation), and can leak in at one edge (Edge Leak).
- **Speed.** At 1/k of normal speed the camera records 1/k as many frames
  per real second, so played back the action runs k times fast. The
  outgoing shot accelerates into the cut and the incoming shot starts fast
  and settles (Speed Up).
- **Motion blur.** The shutter stays open k times longer in real time, so
  each frame smears k times as much motion. The plugin exposes the picture
  over that window in linear light (Motion Blur). It measures how things
  move between the source frames and fills in the positions in between, so
  fast action becomes one continuous smear rather than a stack of separate
  frames.
- **Unsteady camera.** The shutter at the wrong speed lights one side more
  than the other (Uneven Exposure), and an unsteady motor flickers
  (Flicker).

The model works in "odds" space, light ÷ (1 − light). Exposure multiplies
it and fog and halation add to it. Converting back can approach 1.0 but
never reach it. At 0 stops the picture is returned exactly as it came in.

## Install (macOS)

1. Get the `FilmExposure-macOS` artifact from the latest **OFX plugins**
   run in GitHub Actions and unzip it.
2. Run `bash install-macos.sh` in that folder, then restart Resolve.

The install removes the old `FilmFlash.ofx.bundle` if it is there. To
Resolve it is the same plugin, so projects that used FilmFlash open with
Film Exposure in its place, settings kept. If you install by hand, delete
`/Library/OFX/Plugins/FilmFlash.ofx.bundle` first, or Resolve finds the
plugin twice.

It's a universal binary for macOS 11 or later.

## Use

There are two ways to use it.

### For speed-up and motion blur: the effect, on each side of a plain cut

Find it in the Effects library under **OpenFX → Filters → Film Exposure**.
Don't use **OpenFX → Transitions**. Drag it onto each clip itself, not onto
the cut.

DaVinci Resolve doesn't let OFX **transitions** read other frames of their
clips. It always hands back the current frame, which Show Diagnostics
reports as **HOST GAVE THE CURRENT FRAME**. Speed-up and the extra motion
blur need other frames, so for those, use Film Exposure as an **effect**.
Effects do get other frames.

1. Leave a straight cut between the two clips.
2. On the **outgoing** clip, add Film Exposure and set **Timing → Run-out at
   end of clip**. Park the playhead on that clip's **last frame in your
   edit** and press **Set Cut Here**.
3. On the **incoming** clip, add Film Exposure and set **Timing → Run-up at
   start of clip**. Park on its **first frame in your edit** and press
   **Set Cut Here**.
4. Use the same Peak and look settings on both, so the flash matches
   across the cut.

**Set Cut Here matters.** Resolve tells the effect about the whole source
clip, not the part of it you've used. If you use frames 150–400 of a
600-frame clip, "end of clip" would otherwise mean frame 600, outside your
edit, and you'd see nothing. Show Diagnostics says **CUT FRAME NOT SET**
when that's happening.

With Cut Frame set, the speed-up reads into the real frames past your edit
point, from the unused part of the source clip, so there are no freeze
frames. Don't use a compound clip for this: it has no frames past its end.

Speed-up reads past each clip's edit point: ahead past the outgoing clip's
end, and back before the incoming clip's start. Set **Spare Handle Frames**
(default 48) to the handles your clips have. The speed-up is scaled so it
never reads further than that.

The amount of handle *is* the amount of speed-up: the outgoing shot ends
that many frames further into its action than it would have. With the
defaults (a 48-frame ramp, 48 handles) the action averages about 2× and
reaches about 3× at the cut. With 80 handles it reaches about 4×.

### Flash only: the transition

1. Find Film Exposure under **Effects → OpenFX → Transitions** and drag it
   onto a cut.
2. Set the transition to as long as you want the whole run-out/run-up to
   last; 1–2 seconds feels right.

The outgoing shot builds to the flash, the cut happens at the peak (where
it's hidden), and the incoming shot clears.

The transition is flash only. It has no speed or blur controls, because
Resolve only gives transitions the current frame.

**Keyframe** timing (the effect's third option) lets you animate
**Flash (stops)** by hand instead.

| Control | What it does |
| --- | --- |
| Peak (stops) | How far over the flash goes at the cut. 6–8 burns nearly to white |
| Cut Point | Transition only: where the shots change over (and the flash peaks) |
| Peak Hold | Share of the transition held at the peak |
| Run-out Shape | 1 = a motor slowing evenly (creeps up, then shoots off). Higher holds off longer, then rushes |
| Run-up Shape | Higher = the camera gets back up to speed faster, so the flash clears sooner |
| Cut Softness | Transition only: 0 = a hard cut at the peak. Higher = a short dissolve across it |
| Timing | Effect only: Run-out at end of clip / Run-up at start of clip / Keyframe / Off (no flash: for Hand Crank or Shutter Sync on their own) |
| Cut Frame / Set Cut Here | Effect only: the frame the flash peaks on, i.e. the outgoing clip's last frame in the edit, or the incoming clip's first. -1 = the end / start of the whole source clip |
| Length (frames) | Effect only: how many frames the run-out or run-up takes |
| Flash (stops) | Effect only, with Timing = Keyframe: the flash amount to keyframe |
| Flicker | Random frame-to-frame exposure wobble while flashing |

**Film Flash: speed-up** (in the Film Flash group, effect only)

| Control | What it does |
| --- | --- |
| Speed Up | Effect only. How much the action speeds up as the camera slows: 0 = off |
| Speed Curve | **Even Ramp** (default): the action speeds up steadily into the cut and settles steadily after it, where you can see it. **Follows Exposure**: exactly like a real camera (speed = 2^stops), where most of the speed-up happens near the peak, inside the flash |
| Max Speed | How fast the action runs at the cut, before Spare Handle Frames scales it down (default 6×) |
| Speed Ramp (frames) | Effect only, Even Ramp: how many frames before the cut (run-out) or after it (run-up) the speed change spans. Default 48 (2 s at 24 fps). Longer than the flash's Length, so you can see the camera slow before the picture burns out |
| Spare Handle Frames | Effect: handle frames past the clip's edit point. Transition: handles beyond what the transition itself uses. The speed-up (and blur) is scaled so it never reads further than this. More handles = a stronger speed-up |

**Motion Blur** (its own group: used by Film Flash and Hand Crank, effect only)

| Control | What it does |
| --- | --- |
| Motion Blur | Extra blur from the longer exposures of a slow camera: 1 = tied to the exposure, 0 = off |
| Shutter Angle | The camera's shutter at normal speed (180° is standard); a wider shutter smears more |
| Max Blur | Cap on the blur, in frames of action. Higher costs render time (a source frame per frame of blur) |
| Frames | How Film Flash and Hand Crank make their frames. Real Frames (film, the default): a frame with little or no extra blur (under a quarter of a frame) is your footage's own frame, exactly as shot; a longer exposure is that frame streaked along its own motion for as long as the shutter was open. Smooth In-betweens: every moment between frames made up by following the motion |

**Seed** changes every random pattern: the flash's flicker, the crank's
swing, jolts and holds, and the streaks' jitter. **Show Diagnostics**
prints the timing on the picture (see below).

How speed-up works (on the transition; the effect's run-out and run-up are
the two halves of it):

- **Outgoing shot.** The action plays normally at the start of the
  transition, then runs faster and faster into the cut. Running fast uses
  up footage, so it reads into the clip's tail past the edit point.
- **Incoming shot.** It's the mirror image: it starts fast at the cut and
  settles to normal by the end. That means starting further back, in the
  clip's head before the edit point.
- **No jumps.** Both are pinned at the transition's outer ends, so nothing
  jumps where the transition starts or ends.
- **Handles.** How much speed-up you get depends on how much footage
  there is past the edit. Spare Handle Frames tells the plugin how much it
  may use. A 1-second transition with 12 spare frames on each side gives
  roughly a 2× average speed-up into the cut.

**Show Diagnostics** prints, on the frame:
- where the transition is, and how the plugin found its frame step (from
  the Transition value, or from the effect's frame range)
- how far ahead and behind each shot is reading
- how much handle the speed-up wanted and how much it was scaled to fit
- whether Resolve supplied those frames. **HOST GAVE THE CURRENT FRAME**
  means the host isn't letting the plugin read other moments of the clip.
  That's what Resolve does for transitions; use the effect with Run-out /
  Run-up instead. On the effect it also shows the clip's range and which
  frames the flash covers.

Both only add to what the footage already has. With no flash, there's no
extra speed and no extra blur.

**Hand Crank** (effect only)

A camera turned by hand never runs evenly: its speed swings between a
slowest and a fastest. Each frame shows what that does:

- **Slow**: the shutter is open longer. The frame is brighter (half speed
  = one stop over) and more blurred, and because fewer frames were taken,
  the action in it runs fast.
- **Fast**: darker, crisper, and the action runs slow.

On top of that slow swing the hand can **catch** now and then (**Jolts**):
for a frame the camera nearly stops, so that frame flares bright and
blurred and the action jumps on, then it settles back over a frame or two.

And now and then the hand **holds** (**Holds**): it settles at one speed
for a while, anywhere from Slowest to Fastest, then goes back to swinging.
A slow hold is a bright stretch where the action races; a fast one a dark
stretch where it drags. It eases in and out and keeps a little wobble, as
a hand is never quite steady.

**Clip Length** decides what that does to the length of your shot:

- **True Speed (camera)**, the default, is a real hand-cranked camera. The
  swing averages the middle of Slowest and Fastest, the jolts take time
  off that, and the footage goes by at that average speed. A camera slow
  on average plays the whole shot fast and gets through your footage
  early; one fast on average plays it slow. Rough Hand averages about 17
  fps and plays 1.4 times fast; Wild Hand about 15 fps, 1.6 times. The
  time a catch loses stays lost: the action leaps on and stays ahead. So
  does a hold's: after a slow hold the shot is further on for good.
- **Keep Length (sets Fastest)** keeps the shot exactly its length.
  Fastest is set for you, as far above Normal Speed as Slowest is below it
  (Slowest 12 at 24: Fastest 36), so the overcranking makes up the
  undercranking. A catch stalls the camera for a good part of a second,
  and making that up by cranking faster would need three times normal
  speed and darken the whole shot. So a catch's lost time is made up in
  the action instead: it runs a little quick for a couple of seconds while
  the brightness stays with the swing, with no dark patch after a flare.
  A hold is made up the way an operator would: straight after it comes an
  answering hold just as long, as far the other side of Normal Speed. A
  slow, bright hold is followed by a fast, dark one, and the time evens
  out exactly.

Frames are made as on film (**Frames: Real Frames**, the default, in the
Motion Blur group; it sets Film Flash's frames too). A frame with little
or no extra blur is the nearest **real frame** of your footage, exactly as
shot: when the camera runs fast a frame shows twice, when it runs slow one
is skipped, so the action steps unevenly the way undercranked film does.
A slow frame's longer exposure is that real frame **streaked along its own
motion**, in linear light, for just as long as the shutter was open: each
part of the picture drawn out the way it was moving, as light drags across
film. Only the one real frame is used, so where the motion is hard to read
(out-of-focus leaves crossing a moving background) the streak is a little
off, never a doubled or see-through second image. (Adding real frames
together left stepped copies on fast edges, and filling in between two
frames showed both of them where the motion was hard to read.) **Smooth In-betweens** instead makes up every moment
between your frames by following the motion: the action never steps, but
where the motion is hard to follow (things crossing in front of each
other) the picture can bend and shimmer, and it costs more.

For the crank on its own, set **Timing** to **Off**. It also works on top
of a run-out or run-up. The quickest start is a **Crank Preset**:

| Crank Preset | What it looks like |
| --- | --- |
| Steady Swing | The slow drift between slow and fast, smooth (the defaults, no jolts) |
| Rough Hand | An uneven swing, and about two and a half flares a second on screen: now and then a frame flares and the action jumps |
| Wild Hand | A quick, deep swing and five or six flares a second, each a single frame, the picture never still |

Rough Hand and Wild Hand were matched to two reference clips, by how much
the brightness changes from frame to frame, how far it jumps and how often
a frame flares on screen. Each has one set of values for each Clip
Length, and Apply uses the one for the Clip Length you have set: with True
Speed the camera is slow on average, so the same swing and jolts come round
more often on screen, and fewer of them give the same look. Set Clip Length
before pressing Apply. On your footage Rough Hand comes within a few
percent of its reference either way, Wild Hand within about 20%.

| Control | What it does |
| --- | --- |
| Crank Preset / Apply Crank Preset | Pick a look and press Apply: turns Hand Crank on and sets the swing and jolt controls, for the Clip Length you have set. Normal Speed, Exposure Change, Speed Change and Clip Length stay as they are |
| Hand Crank | On / off |
| Slowest (fps) | The camera's speed at the bottom of a swing. At Normal Speed 24: 12 fps is one stop brighter and twice as fast, 6 fps is two stops and four times |
| Fastest (fps) | The camera's speed at the top of a swing. Above Normal Speed the picture is darker and the action slower. With Keep Length it is set for you and greyed out (Show Diagnostics shows the value) |
| Normal Speed (fps) | The speed at which nothing changes: your footage's frame rate. Slowest and Fastest are measured against it |
| Cycle Length (frames) | How long one swing from slow to fast and back takes. Short = a quick flutter; long = each slow-down and speed-up lasts |
| Randomness | 0 = every swing the same, and every one goes all the way to Slowest and Fastest. 1 = no two alike: some short, some long, some shallow, some deep |
| Exposure Change | How much the brightness follows the camera's speed. 1 = as a real camera, 0 = none |
| Speed Change | How much the action speeds up and slows with the camera. 1 = as a real camera, 0 = timing left alone (quicker to play back) |
| Clip Length | True Speed (camera, the default): the footage goes by at the camera's real average speed, so the shot plays fast and ends early when the camera is slow on average (the last frame holds when the footage runs out), or slow when it is fast. Keep Length (sets Fastest): Fastest is set to balance Slowest and the jolts' lost time is made up in the action, so the shot keeps its length |
| Start Frame / Set Start Here | True Speed only: where the action is level with your footage, usually the clip's first frame in your edit. Park there and press Set Start Here. -1 = the start of the whole source clip (Resolve reports the whole clip, so set it) |
| Jolts (per second) | How often the hand catches, on average, at irregular moments. 0 = never (the default) |
| Jolt Speed (fps) | How slow the camera gets when it catches. At Normal Speed 24: 6 fps makes that frame two stops brighter, 3 fps three stops. Each catch gets most of the way there, some all the way |
| Jolt Recovery (frames) | How long the picture takes to settle after a catch. 1 = a single bright frame; more = a flare that fades |
| Holds (per minute) | How often the hand settles at one speed for a while, at irregular moments. Each is at a speed anywhere from Slowest to Fastest. With Keep Length each is answered straight after by one as far the other side of Normal Speed. 0 = none (the default) |
| Hold Length (frames) | About how many frames a hold lasts on screen; each is anywhere from half to twice this. Default 36 |
| Reset Hand Crank | Puts every control in this group back to where it started |
| Seed | (top of the panel) changes the pattern |

The blur follows **Motion Blur**, **Shutter Angle** and **Max Blur** in
the Motion Blur group. Each frame's blur stays within its own slice of time (half
way to the frame before and to the frame after): a slow frame never shows
action from after the next frame.

Things worth knowing:

- **Using True Speed.** The shot plays at its own speed from **Start
  Frame**, so set that and give it footage:
  1. Lengthen the clip in your edit so there's footage to get through.
  2. Park on its first frame and press **Set Start Here**. (Resolve tells
     the plugin about the whole source clip, not where your edit starts.)
  3. Trim the end where you want it.

  Past the end of the footage the last frame holds, and Show Diagnostics
  says **PAST THE FOOTAGE - HOLDING**. Its **TRUE SPEED** line shows how
  fast the shot plays (X1.60 = 1.6 times fast). For a camera slow
  throughout, set a low Slowest and Fastest (say 6 to 24: about 15 fps on
  average, 1.6 times fast). A swing that averages Normal Speed by itself
  (12 to 36 at 24, no jolts) plays the same in both modes.
- **With Keep Length the action stays centred on your edit.** It runs fast
  and slow around it and only reads a few frames either side of the
  current one (2 or 3 at the defaults; more with a long Cycle Length, a
  wide range or long, deep catches). At the very start or end of a clip
  with no handles, it uses the frames there are. Show Diagnostics shows
  the Fastest it has set.
- **Holds take up more of the screen when they're fast.** Hold Length is
  how long a hold lasts on screen, so a slow hold covers more of the
  camera's time than a fast one of the same length. With Keep Length the
  answer to a slow hold lasts as long in the camera's time, so on screen
  it runs several times longer. Show Diagnostics says **HOLDING AT … FPS**
  while the hand holds.
- **With a great many jolts a second** there isn't room for a deep catch:
  each still lasts a frame, but the camera can't get as slow, so very
  frequent jolts are gentler.
- **Slow stretches are shorter on screen than fast ones.** While the
  camera is slow it takes fewer frames, so that time goes by in fewer
  frames. A dip to 3 fps for a second is 3 frames.
- **On one parked frame**, changing these controls changes that frame's
  brightness and blur, and which moment it shows by a frame or two. In a
  shot where little moves, the moment looks the same; the swing shows when
  you play. **Show Diagnostics** prints the camera's speed at the frame,
  the exposure change in stops, and how far from the frame it is reading.
- **Cost.** With Real Frames, a frame without much blur is one source
  frame and the film look; a slow frame reads the frames either side to
  measure the motion, then streaks its own. On a 1920×1400 shot in the
  test host, Wild Hand averages about 39 ms a frame, a long flare up to
  about 250 ms (at 4K about four times that). Smooth In-betweens costs
  more.

**Shutter Sync** (effect and transition)

On a film camera the shutter is closed while the film moves to the next
frame. Put the two out of step (ARRI sold a box to do it on purpose) and
the film is still moving for part of each exposure. Most of the exposure
is sharp; the rest is drawn out along the film's travel. The moving film
passes each spot quickly, so only bright things leave a mark: lamps,
windows and hot edges throw streaks straight up or down the frame.

| Control | What it does |
| --- | --- |
| Out of Sync | The share of each exposure made while the film moves. 0 = off, 0.15 = a touch, 0.4 = strong. Light is moved, not added: even areas stay as they are, and a bright thing gives that share of itself to its streak. Keyframe it to bring the fault in and out |
| Streak Length | How far the film travels in that time, as a percentage of the frame height. 100 with Into Next Frame on gives streaks the full height of the picture |
| Follows | Ties Streak Length to the other effects: **Film Flash**, **Hand Crank**, or both. As a frame gets brighter (the camera slowing) the streaks get longer, and as it gets darker (the camera running fast) shorter. **Nothing** (the default): Streak Length stays as set |
| Follow Amount | How strongly. 1 = each stop brighter doubles Streak Length and each stop darker halves it, up to the full frame height. 0.5 = half as strongly |
| Streak Falloff | 0 = each streak is even along its length, easing out at the far end. Higher = brightest at the light, fading away from it |
| Streak Softness | A smooth sideways blur of the streaks, as a percentage of the frame width. Light that strong spreads in the film, so a streak from a big bright thing is a soft glowing column. 0 = fine lines, one for every bright point |
| Ghost | How much of the streak gathers at its far end instead, as a second, faint picture Streak Length away. It is smeared back toward the real one, densest at the far end, so it reads as a streaky ghost rather than a clean copy. 0 = all streak, 1 = all ghost |
| Streak Direction | Up, Down, or Up & Down |
| Cleanup | Keeps the darker parts of the picture from streaking. 0 = everything smears, a streaky veil over the whole frame. Higher = only lights and bright edges streak, and the rest of the picture is left exactly as it was |
| Highlight Heat | How much hotter than the rest the brightest parts count as, in stops. Rec.709 footage has its highlights clipped, so this is what makes a lamp throw a long streak. Lower it for an even smear of the whole picture |
| Jitter | Frame-to-frame randomness in the amount and length: the fault coming and going |
| Shake | The whole frame jumping out of register, up and down, as a percentage of the frame height. Works with Out of Sync at 0 too |
| Into Next Frame | On film, a streak that leaves the top of one frame lands on the bottom of the next. On: streaks carry on round the frame. Off: they stop at the edge |

The streak is made on the exposure, before the film's shoulder, so it
blooms and rolls off like the rest of the picture and builds with the
flash. It looks best with Exposure set to Film Negative.

**Following the flash or the crank.** A slower camera holds its shutter
open longer, so a shutter out of step with the film catches more of the
film's travel. With **Follows** on Hand Crank, the streaks stretch on
every slow, bright frame (a jolt or a slow hold throws long streaks) and
shrink on the fast, dark ones. On Film Flash they grow as the camera runs
down into the flash, reaching the whole frame at the peak. Show
Diagnostics shows the streaks' length and the stops being followed.

**Streak Preset** sets these controls to a starting point; pick one and
press **Apply Streak Preset**:

| Preset | What you get | Sets |
| --- | --- | --- |
| Crisp Lines | A fine, bright line from every light, fading fast. This is also what the controls start at | Out of Sync 0.15, Length 30, Falloff 2.5, Softness 0, Cleanup 0, Ghost 0 |
| Soft Columns | Broad soft bands from bright things, ending in a faint ghost: a bright subject on a dark ground, as in real timing-shift frames | Out of Sync 0.4, Length 70, Falloff 0.3, Softness 0.2, Cleanup 0.3, Ghost 0.15 |
| Full Fault | The whole frame smeared into long vertical lines with the picture showing through | Out of Sync 0.35, Length 100, Falloff 0.3, Jitter 0.5, Shake 1 |
| Ghosting | A doubled picture that comes and goes while the frame jumps | Out of Sync 0.3, Length 15, Ghost 0.6, Jitter 1, Shake 2 |

Direction, Highlight Heat, Into Next Frame and Follows are left as you have them.

**Film**

| Control | What it does |
| --- | --- |
| Input Encoding | How the images are encoded *where Film Exposure sits*, so stops are real stops. Rec.709 / sRGB / gamma 2.2, linear, DaVinci Intermediate, Cineon, ARRI LogC3 / LogC4, Sony S-Log3, Panasonic V-Log, RED Log3G10, Apple Log, Blackmagic Film Gen 5 |
| Exposure | **Film Negative**: a soft shoulder into white that never clips (works on anything). **Gain**: true stops in linear light. On log footage that's a log offset, like printer lights, and highlights keep going past white for your LUT or output transform to roll off. On Rec.709 footage it clips. **Gamma**: lifts the mids while whites stay put; a hazy, milky flash that never reaches white |
| Film Response | How quickly each stop eats into the picture |
| Colour Shift | Warm drift as the flash builds |
| Highlight Colour | The white the flash burns toward |
| Base Fog / Fog Colour | Milky, coloured lift of the shadows |
| Halation / Halation Size | Red glow around bright areas (size as % of frame width) |
| Scene Ceiling | Scene-referred encodings only: where the flash tops out, in stops above mid grey |

### Log footage

Highlights in Rec.709 footage are already clipped, so any flash on it is
working with a picture that's run out of room. On log, or on a
colour-managed timeline, the highlights still exist above white. Put the
flash there and let your LUT or output transform roll it off:

- **Colour-managed timeline (DaVinci Wide Gamut / Intermediate).** Use
  Input Encoding **DaVinci Intermediate** and Exposure **Gain**, or Film
  Negative for an extra shoulder.
- **Log clips with a LUT or CST on the Color page.** Add Film Exposure as an
  OpenFX on a node *before* the LUT/CST node. Set Input Encoding to the
  camera's log and Exposure to **Gain**.

Set Input Encoding to whatever the picture is at the point where Film Exposure
sits. If the flash looks wrong (oddly flat, or far too strong), the
encoding probably doesn't match. In Film Negative mode, **Scene Ceiling**
sets where the shoulder tops out on scene-referred encodings.

**Camera & Light**

| Control | What it does |
| --- | --- |
| Uneven Exposure | Extra stops on one side of the frame |
| Direction | Which side: 0° left, 90° top, 180° right, 270° bottom |
| Edge Leak / Leak Colour | Light leaking in on that side |

Every control except Input Encoding and Seed can be keyframed.

## Memory and speed

- A frame the plugin doesn't change (outside the flash, with Hand Crank and
  Shutter Sync off) is passed straight through: no memory, no time.
- A flash frame is worked on in place: the plugin holds one copy of the
  frame (33 MB at 1080p, 133 MB at UHD) and nothing else full-size (two
  copies during a soft cut in the transition).
- Motion blur and the hand crank read several source frames, but only two
  are held at once, plus the result, however long the exposure. Before 1.9
  every frame of the exposure was held at once: up to 8 at Max Blur 6.
- The encoding curves are read from tables instead of worked out per
  pixel, which takes about 40% off the time a flash frame costs.
- Nothing is kept between frames.

**Show Diagnostics** ends with a TIME line: how long the frame took and
where it went. FRAMES FROM HOST is Resolve handing over the source frames
the plugin asked for (how many, and how long), COPY is taking them in,
MOTION the in-between pictures and motion blur, LOOK the film look, OUT
writing the result. (With Show Diagnostics on, the plugin asks for one
extra frame to check the host is giving it other moments, so that frame is
counted too.) Measured at 4K on an M1 Max in the test host, a Hand Crank
frame at the defaults is about 76 ms: 12 frames from host, 14 copy, 24
motion, 25 look.

## Build

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The tests load the built plugin in `../ofx-testhost/minihost.cpp`, as a
transition and as an effect. They check:

- both ends of the transition, and Flash 0, return the source untouched
- the cut is near white
- speed-up and motion blur actually read other frames, but never beyond
  the clips' handles (Spare Handle Frames). This includes hosts that don't
  animate the Transition value. Turning them off reads only the current
  frame
- nothing ever passes white, even at 18 stops with everything turned up
- frames rendered out of order match frames rendered in order

`tools/flash_cli` previews the flash on raw video piped through ffmpeg:

```
ffmpeg -i in.mov -f rawvideo -pix_fmt rgb24 - |
  build/flash_cli 1920 1080 --cut 48 --length 36 --peak 8 --leak 0.5 |
  ffmpeg -f rawvideo -pix_fmt rgb24 -s 1920x1080 -r 24 -i - -pix_fmt yuv420p out.mp4
```
