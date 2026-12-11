// Film Exposure (was FilmFlash): an OpenFX effect / transition for DaVinci
// Resolve with three film-camera effects that share one film look:
//   Film Flash    the exposure flash of a camera running down and back up to
//                 speed (as a transition on a cut, or an effect on each clip);
//   Hand Crank    a camera turned by hand: its speed swings, catches, holds;
//   Shutter Sync  the shutter out of step with the film: lights streak.
// Shutter Sync can follow either speed effect: the slower the camera (the
// brighter the frame), the further out of sync, the longer the streaks.
//
// Plain OFX C API; the image work is in FlashEngine.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "FlashEngine.h"
#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxParam.h"
#include "ofxProperty.h"

#if defined(_WIN32)
#define FF_EXPORT extern "C" __declspec(dllexport)
#else
#define FF_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

// (Kept from when it was called FilmFlash: hosts know a plugin by this, so
// projects that used it still find it.)
const char* const kPluginId = "com.lumpy.FilmFlash";
const int kVersionMajor = 1, kVersionMinor = 14;
const char* const kGrouping = "Lumpy";

enum P {
    P_TIMING, P_CUTFRAME, P_FLEN,  // effect only
    P_FLASH,  // effect only
    P_PEAK, P_CUT, P_HOLD, P_RUNOUT, P_RUNUP, P_SOFT,  // transition only
    P_FLICKER, P_SEED,
    P_ENCODING, P_EXPMODE, P_RESPONSE, P_SHIFT, P_HICOL, P_FOG, P_FOGCOL, P_HAL, P_HALSIZE,
    P_UNEVEN, P_ANGLE, P_LEAK, P_LEAKCOL, P_CEILING,
    P_SPEEDUP, P_MAXSPEED, P_BLUR, P_SHUTTER, P_MAXBLUR,
    P_DIAG, P_HANDLES, P_SPEEDCURVE, P_RAMP,
    P_CRANK, P_CRANKSLOW, P_CRANKFAST, P_CRANKFPS, P_CRANKCYCLE, P_CRANKRAND, P_CRANKEXP, P_CRANKSPEED,
    P_JOLTS, P_JOLTFPS, P_JOLTREC, P_CRANKPRESET, P_CRANKFRAMES, P_CRANKLENGTH, P_CRANKSTART, P_HOLDS, P_HOLDLEN,
    P_TSHIFT, P_TSLEN, P_TSFOLLOW, P_TSFOLLOWAMT, P_TSDIR, P_TSHI, P_TSJIT, P_TSSHAKE, P_TSWRAP, P_TSFALL, P_TSCLEAN, P_TSGHOST, P_TSSOFT, P_TSPRESET,
    P_COUNT
};
enum PType { kDbl, kInt, kChoice, kRGB, kBool };
enum Ctx { kBoth, kFilterOnly, kTransitionOnly };

struct PDef {
    P id;
    const char* name;
    PType type;
    Ctx ctx;
    const char* group;
    const char* label;
    const char* hint;
    double def[3];
    double lo, hi, dlo, dhi;
    std::vector<const char*> options;
};

struct GDef {
    const char* name;
    const char* label;
    bool open;
};
// The three effects, each in its own group, then what they share.
const GDef kGroups[] = {{"grpFlash", "Film Flash", true},
                        {"grpCrank", "Hand Crank", false},
                        {"grpShift", "Shutter Sync", false},
                        {"grpBlur", "Motion Blur", false},
                        {"grpFilm", "Film", true},
                        {"grpCamera", "Camera & Light", false}};

const std::vector<PDef>& defs() {
    static const std::vector<PDef> d = {
        {P_TIMING, "timing", kChoice, kFilterOnly, "grpFlash", "Timing",
         "Run-out: the end of this clip builds to the flash as the camera stops (put it on "
         "the outgoing clip). Run-up: the start of this clip comes out of the flash as the "
         "camera gets up to speed (put it on the incoming clip). Keyframe: set Flash (stops) "
         "yourself. Off: no flash, for Hand Crank or Shutter Sync on their own.",
         {1}, 0, 3, 0, 3,
         {"Keyframe Flash (stops)", "Run-out at end of clip", "Run-up at start of clip",
          "Off (no flash)"}},

        {P_CUTFRAME, "cutFrame", kInt, kFilterOnly, "grpFlash", "Cut Frame",
         "The frame the flash peaks on: the last frame of the outgoing clip in your edit "
         "(run-out) or the first frame of the incoming one (run-up). Park there and press Set "
         "Cut Here. -1 = the end / start of the whole source clip.",
         {-1}, -1, 10000000, -1, 10000, {}},

        {P_FLEN, "flashLength", kInt, kFilterOnly, "grpFlash", "Length (frames)",
         "How many frames at the end (run-out) or start (run-up) of the clip the flash takes.",
         {18}, 2, 1000, 4, 72, {}},

        {P_FLASH, "flash", kDbl, kFilterOnly, "grpFlash", "Flash (stops)",
         "Timing = Keyframe only: extra exposure in stops. Keyframe it to build and release "
         "the flash.",
         {0}, -4, 14, 0, 10, {}},

        {P_PEAK, "peak", kDbl, kBoth, "grpFlash", "Peak (stops)",
         "How far over the flash goes at the cut. 6-8 stops burns nearly to white.", {8}, 0, 14,
         0, 12, {}},

        {P_CUT, "cutPoint", kDbl, kTransitionOnly, "grpFlash", "Cut Point",
         "Where in the transition the outgoing shot hands over to the incoming one (and the "
         "flash peaks).",
         {0.5}, 0, 1, 0, 1, {}},

        {P_HOLD, "hold", kDbl, kBoth, "grpFlash", "Peak Hold",
         "Share of the transition held at the peak, around the cut.", {0.08}, 0, 0.8, 0, 0.5, {}},

        {P_RUNOUT, "runOut", kDbl, kBoth, "grpFlash", "Run-out Shape",
         "How the outgoing shot builds. 1 = a motor slowing evenly (creeps up, then shoots "
         "off). Higher = holds off longer, then rushes.",
         {1}, 0.1, 8, 0.25, 4, {}},

        {P_RUNUP, "runUp", kDbl, kBoth, "grpFlash", "Run-up Shape",
         "How fast the incoming shot clears. Higher = the camera gets back up to speed faster.",
         {2}, 0.1, 8, 0.25, 6, {}},

        {P_SOFT, "cutSoftness", kDbl, kTransitionOnly, "grpFlash", "Cut Softness",
         "0 = a hard cut at the peak (hidden by the flash). Higher = a short dissolve across "
         "it.",
         {0}, 0, 0.5, 0, 0.3, {}},

        {P_FLICKER, "flicker", kDbl, kBoth, "grpFlash", "Flicker",
         "Random frame-to-frame exposure wobble while flashing, in stops (an unsteady motor).",
         {0.2}, 0, 3, 0, 1, {}},

        {P_SPEEDUP, "speedUp", kDbl, kFilterOnly, "grpFlash", "Speed Up",
         "The action speeds up as the camera slows (a camera at 1/4 speed plays back 4x "
         "fast). 1 = tied to the exposure like a real camera, 0 = off. Reads further into "
         "the clips' handles.",
         {1}, 0, 2, 0, 1, {}},

        {P_SPEEDCURVE, "speedCurve", kChoice, kFilterOnly, "grpFlash", "Speed Curve",
         "Even Ramp: the action speeds up steadily all the way into the cut (and slows "
         "steadily after it), so you can see it. Follows Exposure: exactly as a real camera, "
         "where most of the speed-up happens near the peak, inside the flash.",
         {0}, 0, 1, 0, 1, {"Even Ramp (easier to see)", "Follows Exposure (physical)"}},

        {P_MAXSPEED, "maxSpeed", kDbl, kFilterOnly, "grpFlash", "Max Speed",
         "How fast the action runs at the cut (before Spare Handle Frames scales it down).",
         {6}, 1, 32, 1, 12, {}},

        {P_RAMP, "speedRamp", kInt, kFilterOnly, "grpFlash", "Speed Ramp (frames)",
         "Even Ramp: how many frames before the cut (run-out) or after it (run-up) the "
         "speed change spans. Longer than the flash Length lets you see the camera slow "
         "before the picture burns out.",
         {48}, 2, 1000, 4, 120, {}},

        {P_HANDLES, "spareHandles", kInt, kFilterOnly, "grpFlash", "Spare Handle Frames",
         "Extra handle frames each clip has beyond what the transition itself uses, for "
         "the speed-up to read. It's scaled down so it never needs more. Raise it if your "
         "clips have long handles: more frames = a stronger speed-up.",
         {48}, 0, 1000, 0, 120, {}},

        {P_CRANKPRESET, "crankPreset", kChoice, kFilterOnly, "grpCrank", "Crank Preset",
         "A starting point for the controls below: pick one and press Apply Crank Preset. "
         "Steady Swing: the camera drifts slow and fast, smoothly. Rough Hand: a short, uneven "
         "swing, and now and then the hand catches: one frame flares bright and the action jumps. "
         "Wild Hand: a quick, deep swing, and five or six flares a second, each a single frame. "
         "Apply uses the values for the Clip Length you have set.",
         {0}, 0, 2, 0, 2, {"Steady Swing", "Rough Hand", "Wild Hand"}},

        {P_CRANK, "crankOn", kBool, kFilterOnly, "grpCrank", "Hand Crank",
         "A camera turned by hand never runs evenly: its speed swings between Slowest and "
         "Fastest. When it is slow, the frame is exposed for longer: brighter, more blurred, "
         "and the action in it runs fast. When it is fast: darker, crisper, slower. For the "
         "crank on its own, set Timing to Off.",
         {0}, 0, 1, 0, 1, {}},

        {P_CRANKSLOW, "crankSlowest", kDbl, kFilterOnly, "grpCrank", "Slowest (fps)",
         "The camera's speed at the bottom of a swing, in frames per second. Half of Normal "
         "Speed is one stop brighter and twice as fast; a quarter is two stops and four times.",
         {12}, 1, 240, 1, 60, {}},

        {P_CRANKFAST, "crankFastest", kDbl, kFilterOnly, "grpCrank", "Fastest (fps)",
         "The camera's speed at the top of a swing, in frames per second. Above Normal Speed "
         "the picture is darker and the action slower. With Clip Length on Keep Length this is "
         "set for you (Show Diagnostics shows it).",
         {32}, 1, 240, 1, 60, {}},

        {P_CRANKFPS, "crankNormal", kDbl, kFilterOnly, "grpCrank", "Normal Speed (fps)",
         "The speed at which nothing changes: your footage's frame rate. Slowest and Fastest "
         "are measured against this.",
         {24}, 1, 240, 12, 60, {}},

        {P_CRANKCYCLE, "crankCycle", kDbl, kFilterOnly, "grpCrank", "Cycle Length (frames)",
         "How long one swing from slow to fast and back takes, in frames. Short = a quick "
         "flutter; long = each slow-down and speed-up lasts.",
         {24}, 2, 480, 4, 120, {}},

        {P_CRANKRAND, "crankRandomness", kDbl, kFilterOnly, "grpCrank", "Randomness",
         "0 = every swing the same, like clockwork. 1 = no two alike: some short, some long, "
         "some shallow, some deep.",
         {0.5}, 0, 1, 0, 1, {}},

        {P_CRANKEXP, "crankExposure", kDbl, kFilterOnly, "grpCrank", "Exposure Change",
         "How much the brightness follows the camera's speed. 1 = as a real camera, 0 = none.",
         {1}, 0, 3, 0, 2, {}},

        {P_CRANKSPEED, "crankSpeed", kDbl, kFilterOnly, "grpCrank", "Speed Change",
         "How much the action speeds up and slows down with the camera. 1 = as a real camera, "
         "0 = the timing is left alone (and playback is quicker). The blur follows Motion "
         "Blur, Shutter Angle and Max Blur under Camera Speed.",
         {1}, 0, 2, 0, 1, {}},

        {P_CRANKLENGTH, "crankClipLength", kChoice, kFilterOnly, "grpCrank", "Clip Length",
         "True Speed: as a real hand-cranked camera. The action runs at the camera's average speed, "
         "so a camera slow on average plays the shot fast and gets through your footage early (the "
         "last frame holds when it runs out: lengthen the clip in your edit, then trim), and one fast "
         "on average plays it slow. Keep Length: Fastest is set for you, from Slowest and the jolts, "
         "so the overcranking makes up exactly for the undercranking and the shot keeps its length.",
         {0}, 0, 1, 0, 1, {"True Speed (camera)", "Keep Length (sets Fastest)"}},

        {P_CRANKSTART, "crankStartFrame", kInt, kFilterOnly, "grpCrank", "Start Frame",
         "True Speed only: the frame where the action is level with your footage, usually the clip's "
         "first frame in your edit. Park there and press Set Start Here. From there the action "
         "runs at the camera's speed. -1 = the start of the whole source clip.",
         {-1}, -1, 10000000, -1, 10000, {}},

        {P_JOLTS, "crankJolts", kDbl, kFilterOnly, "grpCrank", "Jolts (per second)",
         "How often the hand catches. Each time the camera nearly stops for a frame: that frame "
         "flares bright and blurred and the action leaps on, then it settles back. They come at "
         "irregular moments, about this many a second, each a little different. 0 = none.",
         {0}, 0, 6, 0, 6, {}},

        {P_JOLTFPS, "crankJoltSpeed", kDbl, kFilterOnly, "grpCrank", "Jolt Speed (fps)",
         "How slow the camera gets when the hand catches, in frames per second. A quarter of "
         "Normal Speed is two stops brighter on that frame; an eighth is three.",
         {6}, 2, 24, 2, 24, {}},

        {P_JOLTREC, "crankJoltRecovery", kDbl, kFilterOnly, "grpCrank", "Jolt Recovery (frames)",
         "How many frames the picture takes to settle back after a jolt. 1 = a single bright "
         "frame; more = a flare that fades.",
         {3}, 0.5, 24, 0.5, 12, {}},

        {P_HOLDS, "crankHolds", kDbl, kFilterOnly, "grpCrank", "Holds (per minute)",
         "How often the hand settles at one speed for a while before it goes back to swinging. "
         "Each hold is at a speed anywhere from Slowest to Fastest: slow ones are bright and the "
         "action races, fast ones dark and the action drags. With Keep Length each hold is answered "
         "straight after by one as far the other way, so the time evens out. 0 = none.",
         {0}, 0, 30, 0, 12, {}},

        {P_HOLDLEN, "crankHoldLength", kDbl, kFilterOnly, "grpCrank", "Hold Length (frames)",
         "About how many frames a hold lasts on screen; each one is anywhere from half to twice this.",
         {36}, 4, 480, 8, 120, {}},

        {P_TSPRESET, "shiftPreset", kChoice, kBoth, "grpShift", "Streak Preset",
         "A starting point for the controls below: pick one and press Apply Streak Preset. "
         "Crisp Lines: a fine, bright line from every light, fading fast. Soft Columns: broad "
         "soft bands from bright things, ending in a faint ghost, like a real timing-shift "
         "frame of a bright subject on a dark ground. Full Fault: the whole frame smeared into "
         "long lines. Ghosting: a doubled picture that comes and goes while the frame jumps.",
         {0}, 0, 3, 0, 3, {"Crisp Lines", "Soft Columns", "Full Fault", "Ghosting"}},

        {P_TSHIFT, "timingShift", kDbl, kBoth, "grpShift", "Out of Sync",
         "The shutter out of step with the film: the film is still moving for part of each "
         "exposure, so lights and bright things streak up or down the frame. This is how "
         "much light goes into the streaks, as a share of a full exposure. The picture itself "
         "keeps its brightness. 0 = off, 0.15 = a touch, 0.4 = strong.",
         {0}, 0, 1, 0, 0.6, {}},

        {P_TSLEN, "shiftLength", kDbl, kBoth, "grpShift", "Streak Length",
         "How far the film travels in that time, as a percentage of the frame height.", {30}, 0,
         100, 0, 100, {}},

        {P_TSFOLLOW, "shiftFollows", kChoice, kBoth, "grpShift", "Follows",
         "Ties how far out of sync the shutter is to the other effects: as a frame gets brighter "
         "(the camera slowing, in the flash or the crank) the streaks get longer, and as it gets "
         "darker (the camera running fast) shorter. Nothing: Streak Length stays as set.",
         {0}, 0, 3, 0, 3, {"Nothing", "Film Flash", "Hand Crank", "Film Flash and Hand Crank"}},

        {P_TSFOLLOWAMT, "shiftFollowAmount", kDbl, kBoth, "grpShift", "Follow Amount",
         "How strongly Streak Length follows. 1 = each stop brighter doubles it and each stop "
         "darker halves it (up to the full frame height); 0.5 = half as strongly.",
         {1}, 0, 3, 0, 2, {}},

        {P_TSFALL, "shiftFalloff", kDbl, kBoth, "grpShift", "Streak Falloff",
         "0 = each streak is even along its length, easing out at the far end (the film moving "
         "at a steady speed). Higher = brightest at the light and fading away from it (the "
         "film coming to rest).",
         {2.5}, 0, 6, 0, 4, {}},

        {P_TSSOFT, "shiftSoftness", kDbl, kBoth, "grpShift", "Streak Softness",
         "How soft the streaks are across their length, as a percentage of the frame width. "
         "Light that strong spreads in the film, so a real streak is a soft glowing column. "
         "0 = fine lines, one for every bright point.",
         {0}, 0, 3, 0, 1.5, {}},

        {P_TSGHOST, "shiftGhost", kDbl, kBoth, "grpShift", "Ghost",
         "How much of the streak is a second, faint picture instead: the frame caught where "
         "the film was before it moved, Streak Length away. 0 = all streak, 1 = all ghost.",
         {0}, 0, 1, 0, 1, {}},

        {P_TSDIR, "shiftDirection", kChoice, kBoth, "grpShift", "Streak Direction",
         "Which way the streaks run from the lights.", {0}, 0, 2, 0, 2, {"Up", "Down", "Up & Down"}},

        {P_TSCLEAN, "shiftCleanup", kDbl, kBoth, "grpShift", "Cleanup",
         "Keeps the darker parts of the picture from streaking. 0 = everything smears, a veil "
         "over the whole frame. Higher = only lights and bright edges streak and the rest "
         "stays clean.",
         {0}, 0, 1, 0, 1, {}},

        {P_TSHI, "shiftHighlights", kDbl, kBoth, "grpShift", "Highlight Heat",
         "How much hotter than the rest the brightest parts of the picture count as, in "
         "stops. Higher: lamps and windows throw long bright streaks. Lower: an even smear "
         "of the whole picture.",
         {5}, 0, 10, 1, 8, {}},

        {P_TSJIT, "shiftJitter", kDbl, kBoth, "grpShift", "Jitter",
         "Frame-to-frame randomness in the amount and length: the fault coming and going.",
         {0.3}, 0, 1, 0, 1, {}},

        {P_TSSHAKE, "shiftShake", kDbl, kBoth, "grpShift", "Shake",
         "The frame jumping out of register, up and down, as a percentage of the frame "
         "height. Works on its own too.",
         {0}, 0, 20, 0, 5, {}},

        {P_TSWRAP, "shiftWrap", kBool, kBoth, "grpShift", "Into Next Frame",
         "On film a streak that leaves the top of one frame lands on the bottom of the next. "
         "On: streaks carry on round the frame. Off: they stop at the edge.",
         {1}, 0, 1, 0, 1, {}},

        {P_BLUR, "motionBlur", kDbl, kFilterOnly, "grpBlur", "Motion Blur",
         "Longer exposures smear more motion: frames are averaged across the longer shutter "
         "time. 1 = tied to the exposure, 0 = off.",
         {1}, 0, 2, 0, 1, {}},

        {P_SHUTTER, "shutterAngle", kDbl, kFilterOnly, "grpBlur", "Shutter Angle",
         "The camera's shutter angle at normal speed (180 is standard).", {180}, 5, 360, 45,
         360, {}},

        {P_MAXBLUR, "maxBlur", kDbl, kFilterOnly, "grpBlur", "Max Blur",
         "Cap on the blur, in frames of action. More costs render time.", {6}, 0, 32, 0, 12,
         {}},
        {P_CRANKFRAMES, "crankFrames", kChoice, kFilterOnly, "grpBlur", "Frames",
         "How Film Flash and Hand Crank make their frames. Real Frames: a frame with little or no "
         "extra blur is the nearest real frame of your footage, exactly as shot (when the crank "
         "runs fast a frame shows twice, when slow one is skipped, as film steps); a slow frame's "
         "longer exposure is one continuous smear over just the moments the shutter was open. "
         "Smooth In-betweens: the moments between your frames are made up by following the "
         "motion, so the action never steps; smoother, but things can bend and shimmer where the "
         "motion is hard to follow.",
         {0}, 0, 1, 0, 1, {"Real Frames (film)", "Smooth In-betweens"}},
        {P_SEED, "seed", kInt, kBoth, nullptr, "Seed",
         "Changes every random pattern: the flash's flicker, the crank's swing, jolts and holds, "
         "and the streaks' jitter.", {1}, 0,
         1000000, 0, 100, {}},

        {P_DIAG, "diagnostics", kBool, kBoth, nullptr, "Show Diagnostics",
         "Prints the speed-up timing on the picture: where the transition is, how far ahead / "
         "behind each shot is reading, and whether Resolve supplied those frames. For "
         "troubleshooting; turn off for the real render.",
         {0}, 0, 1, 0, 1, {}},

        {P_ENCODING, "encoding", kChoice, kBoth, "grpFilm", "Input Encoding",
         "How the images arriving here are encoded, so stops are real stops. Rec.709 / Gamma "
         "2.4 for a standard timeline; DaVinci Intermediate for a DaVinci Wide Gamut timeline; "
         "the camera's log if the effect sees log footage (before any LUT or CST).",
         {0}, 0, 14, 0, 14,
         {"Rec.709 / Gamma 2.4", "sRGB", "Gamma 2.2", "Linear (display)", "Linear (scene)",
          "DaVinci Intermediate", "Cineon Log", "ARRI LogC3", "ARRI LogC4", "Sony S-Log3",
          "Panasonic V-Log", "RED Log3G10", "Apple Log", "Blackmagic Film Gen 5", "HLG (Rec.2100)"}},

        {P_EXPMODE, "exposureMode", kChoice, kBoth, "grpFilm", "Exposure",
         "Film Negative: a soft shoulder, rolls into white and never clips. Gain: true stops "
         "in linear light (on log footage that's a log offset, like printer lights); "
         "highlights keep going past white for your LUT or output transform to roll off. "
         "Gamma: lifts the mids while whites stay where they are.",
         {0}, 0, 2, 0, 2,
         {"Film Negative (soft shoulder)", "Gain (true stops / log offset)",
          "Gamma (lift mids, whites stay)"}},

        {P_RESPONSE, "response", kDbl, kBoth, "grpFilm", "Film Response",
         "Contrast of the stock's response: how quickly each stop of flash eats into the "
         "picture.",
         {1}, 0.3, 2, 0.5, 1.5, {}},

        {P_SHIFT, "colourShift", kDbl, kBoth, "grpFilm", "Colour Shift",
         "The colour layers differ in speed, so the flash drifts warm as it builds.", {0.5}, 0,
         2, 0, 1, {}},

        {P_HICOL, "highlightColour", kRGB, kBoth, "grpFilm", "Highlight Colour",
         "The white the flash burns toward (the stock and print's clear-base colour).",
         {1, 0.95, 0.84}, 0, 1, 0, 1, {}},

        {P_FOG, "fog", kDbl, kBoth, "grpFilm", "Base Fog",
         "Stray light fogging the base: a milky, coloured lift of the shadows.", {0.35}, 0, 2,
         0, 1, {}},

        {P_FOGCOL, "fogColour", kRGB, kBoth, "grpFilm", "Fog Colour", "Colour of the base fog.",
         {1, 0.62, 0.32}, 0, 1, 0, 1, {}},

        {P_HAL, "halation", kDbl, kBoth, "grpFilm", "Halation",
         "Red glow bleeding around bright areas as they overexpose.", {0.4}, 0, 3, 0, 1, {}},

        {P_HALSIZE, "halationSize", kDbl, kBoth, "grpFilm", "Halation Size",
         "Glow radius, as a percentage of the frame width.", {1}, 0, 10, 0, 4, {}},

        {P_CEILING, "sceneCeiling", kDbl, kBoth, "grpFilm", "Scene Ceiling",
         "Film Negative with a scene-referred encoding (linear scene, log): stops above mid "
         "grey where the shoulder tops out.",
         {6},
         2, 12, 3, 10, {}},

        {P_UNEVEN, "unevenness", kDbl, kBoth, "grpCamera", "Uneven Exposure",
         "Extra stops on one side of the frame than the other (the shutter at the wrong "
         "speed).",
         {0.6}, 0, 4, 0, 2, {}},

        {P_ANGLE, "direction", kDbl, kBoth, "grpCamera", "Direction",
         "Which side gets more light, in degrees: 0 = left, 90 = top, 180 = right, 270 = "
         "bottom.",
         {0}, -360, 360, 0, 360, {}},

        {P_LEAK, "leak", kDbl, kBoth, "grpCamera", "Edge Leak",
         "Light leaking in at that edge as the camera stops.", {0.3}, 0, 3, 0, 1, {}},

        {P_LEAKCOL, "leakColour", kRGB, kBoth, "grpCamera", "Leak Colour",
         "Colour of the light leak.", {1, 0.35, 0.1}, 0, 1, 0, 1, {}},
    };
    return d;
}

const OfxPropertySuiteV1* gProp = nullptr;
const OfxImageEffectSuiteV1* gFx = nullptr;
const OfxParameterSuiteV1* gParam = nullptr;
OfxHost* gHost = nullptr;

struct Instance {
    bool transition = false;
    OfxImageClipHandle src = nullptr, from = nullptr, to = nullptr, dst = nullptr;
    OfxParamHandle h[P_COUNT] = {};
    OfxParamHandle transitionParam = nullptr;
    OfxPropertySetHandle effectProps = nullptr;
};

struct Values {
    double v[P_COUNT][3] = {};
    float f(P p, int i = 0) const { return float(v[p][i]); }
};

Instance* getInstance(OfxImageEffectHandle e) {
    OfxPropertySetHandle props;
    gFx->getPropertySet(e, &props);
    void* p = nullptr;
    gProp->propGetPointer(props, kOfxPropInstanceData, 0, &p);
    return static_cast<Instance*>(p);
}

Values readValues(Instance* in, double t) {
    Values vals;
    for (const PDef& d : defs()) {
        for (int i = 0; i < 3; ++i) vals.v[d.id][i] = d.def[i];
        OfxParamHandle h = in->h[d.id];
        if (!h) continue;
        if (d.type == kDbl) {
            gParam->paramGetValueAtTime(h, t, &vals.v[d.id][0]);
        } else if (d.type == kRGB) {
            gParam->paramGetValueAtTime(h, t, &vals.v[d.id][0], &vals.v[d.id][1], &vals.v[d.id][2]);
        } else {
            int x = int(d.def[0]);
            if (gParam->paramGetValueAtTime(h, t, &x) == kOfxStatOK) vals.v[d.id][0] = x;
        }
    }
    return vals;
}

flash::Look lookFrom(const Values& v) {
    flash::Look lk;
    lk.encoding = std::min(std::max(int(v.v[P_ENCODING][0]), 0), int(flash::kEncodingCount) - 1);
    lk.exposureMode = std::min(std::max(int(v.v[P_EXPMODE][0]), 0), 2);
    lk.response = v.f(P_RESPONSE);
    lk.colourShift = v.f(P_SHIFT);
    for (int i = 0; i < 3; ++i) {
        lk.highlightColour[i] = v.f(P_HICOL, i);
        lk.fogColour[i] = v.f(P_FOGCOL, i);
        lk.leakColour[i] = v.f(P_LEAKCOL, i);
    }
    lk.fog = v.f(P_FOG);
    lk.halation = v.f(P_HAL);
    lk.unevenness = v.f(P_UNEVEN);
    lk.angle = v.f(P_ANGLE);
    lk.leak = v.f(P_LEAK);
    lk.sceneCeiling = v.f(P_CEILING);
    lk.upSign = +1;  // OFX images are bottom-up
    return lk;
}

uint64_t mix64(uint64_t x);

bool shiftOn(const Values& v) { return v.v[P_TSHIFT][0] > 0.0 || v.v[P_TSSHAKE][0] > 0.0; }

// How many stops brighter than normal the effects Shutter Sync follows make
// this frame (less than 0 when darker).
float followStops(const Values& v, float flashStops, float crankStops) {
    const int f = int(std::lround(v.v[P_TSFOLLOW][0]));
    const float s = ((f == 1 || f == 3) ? flashStops : 0.f) + ((f == 2 || f == 3) ? crankStops : 0.f);
    return std::isfinite(s) ? s : 0.f;
}

// Shutter Sync (the shutter out of step with the film) for one frame of a
// picture `height` pixels tall. `stops`: from followStops. A slower camera
// leaves the shutter open longer while the film is still moving, so it
// gets further out of sync: each stop brighter (at Follow Amount 1) doubles
// how far the film travels, up to the whole frame.
void shiftFor(const Values& v, int frame, int width, int height, float stops, flash::Look& lk) {
    if (!shiftOn(v)) return;
    auto rnd = [&](int which) {  // -1 .. 1, different for every frame
        const uint64_t h = mix64(mix64(uint64_t(v.v[P_SEED][0]) + 7919u * uint64_t(which + 1)) ^
                                 uint64_t(int64_t(frame) + (int64_t(1) << 41)));
        return float(h >> 40) / 16777216.f * 2.f - 1.f;
    };
    const float jit = v.f(P_TSJIT);
    lk.shiftAmount = std::min(std::max(v.f(P_TSHIFT) * (1.f + jit * rnd(0)), 0.f), 0.95f);
    lk.shiftLength = std::max(0.f, v.f(P_TSLEN) / 100.f * float(height) * (1.f + 0.5f * jit * rnd(1)));
    if (stops != 0.f) {
        const float k = std::exp2(std::min(std::max(v.f(P_TSFOLLOWAMT) * stops, -12.f), 12.f));
        lk.shiftLength = std::min(lk.shiftLength * k, float(height));
    }
    const int dirChoice = int(v.v[P_TSDIR][0]);
    lk.shiftDirection = dirChoice == 0 ? +1 : dirChoice == 1 ? -1 : 0;
    lk.shiftFalloff = v.f(P_TSFALL);
    lk.shiftCleanup = v.f(P_TSCLEAN);
    lk.shiftGhost = v.f(P_TSGHOST);
    lk.shiftSoften = v.f(P_TSSOFT) / 100.f * float(width);
    lk.shiftHighlights = v.f(P_TSHI);
    lk.shiftWrap = v.v[P_TSWRAP][0] != 0.0;
    const float r = rnd(2);  // mostly small jumps, now and then a big one
    lk.shiftRoll = int(std::lround(v.f(P_TSSHAKE) / 100.f * float(height) * r * std::fabs(r)));
}

uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

// What frame t needs: the flash in stops, and how much of the incoming shot
// to show (0 = all outgoing / the single source, 1 = all incoming).
struct Plan {
    float stops = 0.f;
    float toWeight = 0.f;
    double sFrom = 0, sTo = 0;  // source times (speed-up), sFrom is also the effect's
    float blur = 0.f;           // extra exposure window, source frames
    // For Show Diagnostics.
    double p = 0, dp = 0, rangeLo = 0, rangeHi = 0;
    int dpSource = 0;           // 0 none, 1 Transition param, 2 effect frame range
    float speedNow = 1.f;
    double wantFrom = 0, wantTo = 0, scaleFrom = 1, scaleTo = 1;
    int timing = 0;             // effect: 0 keyframe, 1 run-out, 2 run-up
    int cutFrame = -1;
    bool haveRange = false;
    double regionLo = 0, regionHi = 0, speedLo = 0, speedHi = 0;
    double readMin = -1e18, readMax = 1e18;  // never read source frames outside this
    bool between = false;       // make the in-between picture when sFrom falls between frames
    bool realFrames = false;    // real frames only (nearest frame; blur = real frames added): Frames in Motion Blur
    double crankRate = 1.0;     // hand crank: the camera's speed at this frame, x normal
    double crankFps = 0.0;      // ... and in frames per second
    bool crankOn = false;
    bool trueSpeed = false;     // hand crank: True Speed (the action at the camera's real speed)
    double crankMean = 1.0;     // ... the film's average speed, x normal
    double crankFastest = 0.0;  // the swing's fastest, fps (Keep Length works it out)
    double holdFps = 0.0;       // the speed the hand is holding at, fps (0 = not holding)
    float flashStops = 0.f;     // the extra exposure from the flash alone (Shutter Sync can follow it)
    float crankStops = 0.f;     // ... and from the crank's speed alone
    int crankStart = -1;        // ... the Start Frame as set (-1 = not set)
    double crankFrom = 0.0;     // ... the frame it starts from
    bool heldAtEnd = false;     // ... past the footage: holding its last (or first) frame
    bool identity(double t) const {
        return stops == 0.f && blur == 0.f && std::fabs(sFrom - t) < 1e-9 && std::fabs(sTo - t) < 1e-9 &&
               (toWeight == 0.f || toWeight == 1.f);
    }
};

flash::Crank crankFrom(const Values& v) {
    flash::Crank c;
    c.on = v.v[P_CRANK][0] != 0.0;
    c.slowest = v.f(P_CRANKSLOW);
    c.fastest = v.f(P_CRANKFAST);
    c.normal = v.f(P_CRANKFPS);
    c.cycle = v.f(P_CRANKCYCLE);
    c.randomness = v.f(P_CRANKRAND);
    c.jolts = v.f(P_JOLTS);
    c.joltFps = v.f(P_JOLTFPS);
    c.joltRecovery = v.f(P_JOLTREC);
    c.seed = uint32_t(v.v[P_SEED][0]);
    c.keepLength = int(std::lround(v.v[P_CRANKLENGTH][0])) == 1;
    c.holds = v.f(P_HOLDS);
    c.holdLength = v.f(P_HOLDLEN);
    c.start = v.v[P_CRANKSTART][0];
    return c;
}

// The clip's extent: the effect's frame range, else the source clip's.
// (Resolve reports the whole source clip here, not the part in the edit.)
bool clipRange(Instance* in, double range[2]) {
    range[0] = range[1] = 0;
    bool ok = in->effectProps &&
              gProp->propGetDoubleN(in->effectProps, kOfxImageEffectPropFrameRange, 2, range) == kOfxStatOK &&
              range[1] > range[0];
    if (!ok && in->src) {
        OfxPropertySetHandle cp = nullptr;
        ok = gFx->clipGetPropertySet(in->src, &cp) == kOfxStatOK && cp &&
             gProp->propGetDoubleN(cp, kOfxImageEffectPropFrameRange, 2, range) == kOfxStatOK &&
             range[1] > range[0];
    }
    return ok;
}

flash::Speed speedFrom(const Values& v) {
    flash::Speed sp;
    sp.speedUp = v.f(P_SPEEDUP);
    sp.maxSpeed = v.f(P_MAXSPEED);
    sp.blur = v.f(P_BLUR);
    sp.shutter = v.f(P_SHUTTER);
    sp.maxBlur = v.f(P_MAXBLUR);
    return sp;
}

Plan planFor(Instance* in, const Values& v, double t) {
    Plan pl;
    pl.sFrom = pl.sTo = t;
    const int frame = int(std::lround(t));
    flash::Speed sp = speedFrom(v);
    if (in->transition) {
        // DaVinci Resolve answers a transition's request for any other frame
        // with the current one, so speed-up and extra blur can't work there.
        // They live on the effect (Run-out / Run-up) instead.
        sp.speedUp = 0.f;
        sp.blur = 0.f;
    }
    if (in->transition) {
        double p = 0, pn = 0, pp = 0;
        if (in->transitionParam) {
            gParam->paramGetValueAtTime(in->transitionParam, t, &p);
            gParam->paramGetValueAtTime(in->transitionParam, t + 1, &pn);
            gParam->paramGetValueAtTime(in->transitionParam, t - 1, &pp);
        }
        flash::Envelope e;
        e.peak = v.f(P_PEAK);
        e.cut = v.f(P_CUT);
        e.hold = v.f(P_HOLD);
        e.runOut = v.f(P_RUNOUT);
        e.runUp = v.f(P_RUNUP);
        e.flicker = v.f(P_FLICKER);
        e.seed = uint32_t(v.v[P_SEED][0]);
        pl.stops = flash::envelopeStops(e, float(p), frame);
        pl.blur = flash::blurFrames(sp, pl.stops);

        // Speed-up: each output frame advances the action by speedFactor
        // source frames. The outgoing shot is pinned at the transition's
        // start and runs ahead; the incoming shot is pinned at its end and
        // starts behind. Needs the transition's frame step, from how the
        // host animates the Transition param.
        // The step comes from the Transition param if the host animates it;
        // otherwise from the effect's frame range (the transition's span).
        double dp = pn - p;
        if (!(dp > 1e-6)) dp = p - pp;
        pl.dpSource = dp > 1e-6 ? 1 : 0;
        double range[2] = {0, 0};
        if (in->effectProps &&
            gProp->propGetDoubleN(in->effectProps, kOfxImageEffectPropFrameRange, 2, range) == kOfxStatOK) {
            pl.rangeLo = range[0];
            pl.rangeHi = range[1];
            if (!pl.dpSource && range[1] - range[0] >= 1.0) {
                dp = 1.0 / (range[1] - range[0]);
                pl.dpSource = 2;
            }
        }
        pl.p = p;
        pl.dp = pl.dpSource ? dp : 0.0;
        pl.speedNow = 1.f;
        if (sp.speedUp > 0.f && pl.dpSource) {
            flash::Envelope e0 = e;
            e0.flicker = 0.f;  // timing follows the motor, not the flicker
            const float cut = std::min(std::max(v.f(P_CUT), 0.001f), 0.999f);
            const bool even = int(v.v[P_SPEEDCURVE][0]) == 0;
            // Extra source frames the action advances during the frame at q.
            auto extra = [&](double q) -> double {
                if (even) {
                    double u = q < cut ? q / cut : (1.0 - q) / (1.0 - cut);
                    u = std::min(std::max(u, 0.0), 1.0);
                    return (std::max(1.0, double(sp.maxSpeed)) - 1.0) * u * sp.speedUp;
                }
                return flash::speedFactor(sp, flash::envelopeStops(e0, float(q), 0)) - 1.0;
            };
            const int M = std::min(20000, int(std::lround(1.0 / dp)));
            const int i = std::min(M, std::max(0, int(std::lround(p / dp))));
            double xFrom = 0, xTo = 0, before = 0, after = 0;
            for (int j = 0; j < M; ++j) {
                const double q = j * dp, x = extra(q);
                if (q < cut) {
                    xFrom += x;
                    if (j < i) before += x;
                } else {
                    xTo += x;
                    if (j >= i) after += x;
                }
            }
            // Never read further past the edit than the clips have.
            const double budget = std::max(0.0, v.v[P_HANDLES][0]);
            pl.wantFrom = xFrom;
            pl.wantTo = xTo;
            pl.scaleFrom = xFrom > budget ? budget / xFrom : 1.0;
            pl.scaleTo = xTo > budget ? budget / xTo : 1.0;
            pl.sFrom = t + before * pl.scaleFrom;
            pl.sTo = t - after * pl.scaleTo;
            pl.speedNow = float(1.0 + extra(p) * (p < cut ? pl.scaleFrom : pl.scaleTo));
        }
        const float s = v.f(P_SOFT), c = v.f(P_CUT);
        if (s <= 0.f) {
            pl.toWeight = p >= c ? 1.f : 0.f;
        } else {
            float x = std::min(std::max((float(p) - (c - s / 2)) / s, 0.f), 1.f);
            pl.toWeight = x * x * (3.f - 2.f * x);
        }
    } else {
        pl.timing = std::min(std::max(int(v.v[P_TIMING][0]), 0), 3);
        if (pl.timing == 3) {
            // No flash.
        } else if (pl.timing == 0) {
            float stops = v.f(P_FLASH);
            const float fl = v.f(P_FLICKER);
            if (fl > 0.f && stops > 0.f) {
                uint64_t hsh = mix64(mix64(uint64_t(v.v[P_SEED][0])) ^ uint64_t(int64_t(frame) + (int64_t(1) << 40)));
                float r = float(hsh >> 40) / 16777216.f * 2.f - 1.f;
                stops = std::max(0.f, stops + fl * r * std::min(1.f, stops / 2.f));
            }
            pl.stops = stops;
            pl.blur = flash::blurFrames(sp, stops);
        } else {
            double range[2] = {0, 0};
            bool ok = clipRange(in, range);
            pl.haveRange = ok;
            pl.rangeLo = range[0];
            pl.rangeHi = range[1];
            // Cut Frame overrides the clip's end (run-out) or start (run-up):
            // hosts report the whole source clip, not the part used in the edit.
            const int cutFrame = int(v.v[P_CUTFRAME][0]);
            pl.cutFrame = cutFrame;
            if (cutFrame >= 0) {
                if (pl.timing == 1) {
                    range[1] = cutFrame;
                    range[0] = ok ? std::min(range[0], double(cutFrame)) : cutFrame - 1000000.0;
                } else {
                    range[0] = cutFrame;
                    range[1] = ok ? std::max(range[1], double(cutFrame)) : cutFrame + 1000000.0;
                }
                ok = true;
            }
            if (ok) {
                const int lo = int(std::lround(range[0])), hi = int(std::lround(range[1]));
                const int L = std::min(std::max(int(v.v[P_FLEN][0]), 2), hi - lo + 1);
                const bool runOut = pl.timing == 1;
                const int a = runOut ? hi - L + 1 : lo;  // the flash's frames: a .. a+L-1
                pl.regionLo = a;
                pl.regionHi = a + L - 1;
                const double budget = std::max(0.0, v.v[P_HANDLES][0]);
                if (runOut) pl.readMax = hi + budget;
                else pl.readMin = lo - budget;
                // Map onto the transition envelope: a run-out is its first
                // half (peak at the clip's last frame), a run-up its second.
                flash::Envelope e;
                e.peak = v.f(P_PEAK);
                e.cut = 0.5f;
                e.hold = v.f(P_HOLD);
                e.runOut = v.f(P_RUNOUT);
                e.runUp = v.f(P_RUNUP);
                e.flicker = v.f(P_FLICKER);
                e.seed = uint32_t(v.v[P_SEED][0]);
                auto envP = [&](int f) {
                    double q = double(f - a) / double(L - 1);
                    return runOut ? 0.5 * q : 0.5 + 0.5 * q;
                };
                const bool inFlash = frame >= a && frame <= a + L - 1;
                if (inFlash) {
                    pl.p = envP(frame);
                    pl.stops = flash::envelopeStops(e, float(pl.p), frame);
                    pl.blur = flash::blurFrames(sp, pl.stops);
                }
                // Speed-up. Even Ramp runs over Speed Ramp frames (which can
                // start before the flash, so the slowing camera is visible
                // while the picture still is); Follows Exposure uses the flash.
                const bool even = int(v.v[P_SPEEDCURVE][0]) == 0;
                const int R = even ? std::min(std::max(int(v.v[P_RAMP][0]), L), hi - lo + 1) : L;
                const int as = runOut ? hi - R + 1 : lo;  // speed region: as .. as+R-1
                pl.speedLo = as;
                pl.speedHi = as + R - 1;
                if (sp.speedUp > 0.f && frame >= as && frame <= as + R - 1) {
                    flash::Envelope e0 = e;
                    e0.flicker = 0.f;
                    auto extra = [&](int f) -> double {
                        if (even) {
                            double q = R > 1 ? double(f - as) / double(R - 1) : 1.0;
                            double u = runOut ? q : 1.0 - q;
                            return (std::max(1.0, double(sp.maxSpeed)) - 1.0) * u * sp.speedUp;
                        }
                        if (f < a || f > a + L - 1) return 0.0;
                        return flash::speedFactor(sp, flash::envelopeStops(e0, float(envP(f)), 0)) - 1.0;
                    };
                    double total = 0, part = 0;
                    for (int f = as; f < as + R; ++f) {
                        const double x = extra(f);
                        total += x;
                        if (runOut ? f < frame : f >= frame) part += x;
                    }
                    const double scale = total > budget ? budget / total : 1.0;
                    pl.wantFrom = total;
                    pl.scaleFrom = scale;
                    // Run-out reads ahead (past the clip's end), run-up behind
                    // (before its start), pinned where the speed-up begins / ends.
                    pl.sFrom = runOut ? t + part * scale : t - part * scale;
                    pl.speedNow = float(1.0 + extra(frame) * scale);
                }
            }
        }
        // Hand crank, on top of whatever the flash is doing. This frame was
        // taken at real time tau with the crank at `rate` x normal speed: the
        // shutter was open 1/rate as long (brighter, more blur), and the
        // action has got to tau, not t.
        flash::Crank ck = crankFrom(v);
        if (ck.on) {
            pl.crankOn = true;
            pl.crankFastest = flash::crankFastestUsed(ck);
            pl.crankMean = flash::crankMean(ck);
            if (!ck.keepLength) {
                // True Speed runs the action from Start Frame (else the start
                // of the source clip) and, as it gets through the footage
                // faster than the edit, reads past the clip's end: past the
                // footage itself, the last frame holds.
                double range[2] = {0, 0};
                const bool known = clipRange(in, range);
                pl.trueSpeed = true;
                pl.crankStart = int(v.v[P_CRANKSTART][0]);
                ck.start = pl.crankStart >= 0 ? double(pl.crankStart) : known ? range[0] : 0.0;
                pl.crankFrom = ck.start;
                if (known) {
                    pl.readMin = std::max(pl.readMin, range[0]);
                    pl.readMax = std::min(pl.readMax, range[1]);
                }
            }
            const double tau = flash::crankTime(ck, t);
            const double rate = flash::crankRate(ck, tau);
            pl.holdFps = flash::crankHoldFps(ck, tau);
            const float camStops = float(-std::log2(rate));
            pl.flashStops = pl.stops;
            pl.crankStops = camStops;
            pl.crankRate = rate;
            pl.crankFps = rate * std::max(1.0, double(ck.normal));
            const double speedChange = v.f(P_CRANKSPEED);
            const double base = pl.sFrom;  // (where the flash's own timing has this frame)
            pl.sFrom += (tau - t) * speedChange;
            pl.blur = flash::blurFrames(sp, pl.stops + camStops);
            // A frame is exposed only in its own slice of time: from half way
            // since the frame before to half way to the next. A slow frame's
            // blur is long, and centred on its moment it would reach past the
            // next frame's moment, so the action would jump on and then back.
            // So it is kept to its slice (the brightness stays as it is).
            {
                const double step = pl.speedNow > 0.f ? double(pl.speedNow) : 1.0;  // (the flash's own pace)
                const double before = base - step + (flash::crankTime(ck, t - 1.0) - (t - 1.0)) * speedChange;
                const double after = base + step + (flash::crankTime(ck, t + 1.0) - (t + 1.0)) * speedChange;
                const double lo = std::max(pl.sFrom - pl.blur / 2.0, 0.5 * (before + pl.sFrom));
                const double hi = std::min(pl.sFrom + pl.blur / 2.0, 0.5 * (pl.sFrom + after));
                if (hi - lo < pl.blur - 1e-9) {
                    pl.sFrom = 0.5 * (lo + hi);
                    pl.blur = float(std::max(hi - lo, 0.0));
                }
            }
            pl.stops += camStops * v.f(P_CRANKEXP);
            pl.between = int(std::lround(v.v[P_CRANKFRAMES][0])) != 0;
            pl.heldAtEnd = pl.trueSpeed && (pl.sFrom > pl.readMax + 0.5 || pl.sFrom < pl.readMin - 0.5);
        }
    }
    if (!pl.crankOn) pl.flashStops = pl.stops;
    // Frames (in Motion Blur): how the flash's and the crank's blur is made,
    // from real frames added together or by following the motion.
    if (!in->transition) pl.realFrames = int(std::lround(v.v[P_CRANKFRAMES][0])) == 0;
    return pl;
}

// Where the time of one render goes, in milliseconds (Show Diagnostics and
// the FILMFLASH_LOG trace): the host handing over source frames, copying
// them, the motion work (in-between pictures, motion blur), the film look,
// and writing the output. A render runs on one thread, so each thread keeps
// its own.
double msNow() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
struct Times {
    double host = 0, copy = 0, motion = 0, look = 0, out = 0, total = 0;
    int frames = 0;  // source frames asked of the host
};
thread_local Times* tTimes = nullptr;
struct Stopwatch {  // adds the time it was alive to `slot` (when there is a Times to add to)
    double* slot;
    double t0;
    explicit Stopwatch(double Times::*m) : slot(tTimes ? &(tTimes->*m) : nullptr), t0(msNow()) {}
    ~Stopwatch() {
        if (slot) *slot += msNow() - t0;
    }
};

bool fetch(OfxImageClipHandle clip, double t, flash::Image& img, OfxRectI& bounds) {
    OfxPropertySetHandle h = nullptr;
    if (tTimes) ++tTimes->frames;
    {
        Stopwatch sw(&Times::host);
        if (!clip || gFx->clipGetImage(clip, t, nullptr, &h) != kOfxStatOK || !h) return false;
    }
    Stopwatch sw(&Times::copy);
    void* data = nullptr;
    int rowBytes = 0;
    char* depth = nullptr;
    char* comps = nullptr;
    gProp->propGetPointer(h, kOfxImagePropData, 0, &data);
    gProp->propGetInt(h, kOfxImagePropRowBytes, 0, &rowBytes);
    gProp->propGetIntN(h, kOfxImagePropBounds, 4, &bounds.x1);
    gProp->propGetString(h, kOfxImageEffectPropPixelDepth, 0, &depth);
    gProp->propGetString(h, kOfxImageEffectPropComponents, 0, &comps);
    const int w = bounds.x2 - bounds.x1, hh = bounds.y2 - bounds.y1;
    bool ok = data && w > 0 && hh > 0 && depth && comps &&
              !std::strcmp(depth, kOfxBitDepthFloat) && !std::strcmp(comps, kOfxImageComponentRGBA);
    if (ok) {
        img.w = w;
        img.h = hh;
        const size_t rowFloats = size_t(w) * 4;
        if (rowBytes == int(rowFloats * sizeof(float))) {
            // Rows packed together: one copy, without clearing the memory first.
            const float* p = static_cast<const float*>(data);
            img.px.assign(p, p + rowFloats * size_t(hh));
        } else {
            img.px.resize(rowFloats * size_t(hh));
            for (int y = 0; y < hh; ++y)
                std::memcpy(img.row(y), static_cast<const char*>(data) + std::ptrdiff_t(y) * rowBytes,
                            rowFloats * sizeof(float));
        }
    }
    gFx->clipReleaseImage(h);
    return ok;
}

// ---------------------------------------------------------------- actions

OfxStatus onLoad() {
    if (!gHost) return kOfxStatErrMissingHostFeature;
    gProp = static_cast<const OfxPropertySuiteV1*>(gHost->fetchSuite(gHost->host, kOfxPropertySuite, 1));
    gFx = static_cast<const OfxImageEffectSuiteV1*>(gHost->fetchSuite(gHost->host, kOfxImageEffectSuite, 1));
    gParam = static_cast<const OfxParameterSuiteV1*>(gHost->fetchSuite(gHost->host, kOfxParameterSuite, 1));
    return (gProp && gFx && gParam) ? kOfxStatOK : kOfxStatErrMissingHostFeature;
}

OfxStatus describe(OfxImageEffectHandle effect) {
    OfxPropertySetHandle p;
    gFx->getPropertySet(effect, &p);
    gProp->propSetString(p, kOfxPropLabel, 0, "Film Exposure");
    gProp->propSetString(p, kOfxImageEffectPluginPropGrouping, 0, kGrouping);
    gProp->propSetString(p, kOfxPropPluginDescription, 0,
                         "The exposure flash of a film camera running down and back up to "
                         "speed, with the soft shoulder, fog and halation of an overexposed "
                         "negative. As a transition: the flash only. For the camera's "
                         "speed-up and motion blur too, use it as an effect on each clip "
                         "(Timing: Run-out on the outgoing clip, Run-up on the incoming).");
    gProp->propSetString(p, kOfxImageEffectPropSupportedContexts, 0, kOfxImageEffectContextTransition);
    gProp->propSetString(p, kOfxImageEffectPropSupportedContexts, 1, kOfxImageEffectContextFilter);
    gProp->propSetString(p, kOfxImageEffectPropSupportedContexts, 2, kOfxImageEffectContextGeneral);
    gProp->propSetString(p, kOfxImageEffectPropSupportedPixelDepths, 0, kOfxBitDepthFloat);
    gProp->propSetInt(p, kOfxImageEffectPropSupportsTiles, 0, 0);
    gProp->propSetInt(p, kOfxImageEffectPropTemporalClipAccess, 0, 1);
    gProp->propSetInt(p, kOfxImageEffectPropSupportsMultiResolution, 0, 1);
    gProp->propSetInt(p, kOfxImageEffectPropSupportsMultipleClipDepths, 0, 0);
    gProp->propSetInt(p, kOfxImageEffectPluginPropHostFrameThreading, 0, 0);
    gProp->propSetString(p, kOfxImageEffectPluginRenderThreadSafety, 0, kOfxImageEffectRenderFullySafe);
    return kOfxStatOK;
}

void defineClip(OfxImageEffectHandle effect, const char* name) {
    OfxPropertySetHandle c;
    gFx->clipDefine(effect, name, &c);
    gProp->propSetString(c, kOfxImageEffectPropSupportedComponents, 0, kOfxImageComponentRGBA);
    gProp->propSetInt(c, kOfxImageEffectPropSupportsTiles, 0, 0);
    if (std::strcmp(name, kOfxImageEffectOutputClipName) != 0)
        gProp->propSetInt(c, kOfxImageEffectPropTemporalClipAccess, 0, 1);
}

OfxStatus describeInContext(OfxImageEffectHandle effect, OfxPropertySetHandle inArgs) {
    char* context = nullptr;
    gProp->propGetString(inArgs, kOfxImageEffectPropContext, 0, &context);
    const bool transition = context && !std::strcmp(context, kOfxImageEffectContextTransition);
    if (transition) {
        defineClip(effect, kOfxImageEffectTransitionSourceFromClipName);
        defineClip(effect, kOfxImageEffectTransitionSourceToClipName);
    } else {
        defineClip(effect, kOfxImageEffectSimpleSourceClipName);
    }
    defineClip(effect, kOfxImageEffectOutputClipName);

    OfxParamSetHandle ps;
    gFx->getParamSet(effect, &ps);
    OfxPropertySetHandle p;
    if (transition) {
        // Mandated by OFX; the host animates it from 0 to 1 across the transition.
        gParam->paramDefine(ps, kOfxParamTypeDouble, kOfxImageEffectTransitionParamName, &p);
        gProp->propSetString(p, kOfxPropLabel, 0, "Transition");
        gProp->propSetDouble(p, kOfxParamPropDefault, 0, 0.0);
        gProp->propSetDouble(p, kOfxParamPropMin, 0, 0.0);
        gProp->propSetDouble(p, kOfxParamPropMax, 0, 1.0);
        gProp->propSetDouble(p, kOfxParamPropDisplayMin, 0, 0.0);
        gProp->propSetDouble(p, kOfxParamPropDisplayMax, 0, 1.0);
    }

    const char* openGroup = nullptr;
    for (const PDef& d : defs()) {
        if (d.ctx == kFilterOnly && transition) continue;
        if (d.ctx == kTransitionOnly && !transition) continue;
        if (d.group && (!openGroup || std::strcmp(openGroup, d.group))) {
            for (const GDef& g : kGroups)
                if (!std::strcmp(g.name, d.group)) {
                    OfxPropertySetHandle gp;
                    gParam->paramDefine(ps, kOfxParamTypeGroup, g.name, &gp);
                    gProp->propSetString(gp, kOfxPropLabel, 0, g.label);
                    gProp->propSetInt(gp, kOfxParamPropGroupOpen, 0, g.open ? 1 : 0);
                }
            openGroup = d.group;
        }
        if (d.id == P_TSPRESET && !transition) {
            // Reset Hand Crank closes the Hand Crank group (its controls are defined just before).
            OfxPropertySetHandle bp;
            gParam->paramDefine(ps, kOfxParamTypePushButton, "resetCrank", &bp);
            gProp->propSetString(bp, kOfxPropLabel, 0, "Reset Hand Crank");
            gProp->propSetString(bp, kOfxParamPropHint, 0, "Put every Hand Crank control back to where it started.");
            gProp->propSetString(bp, kOfxParamPropParent, 0, "grpCrank");
        }
        if (d.id == P_CRANKFRAMES && !transition) {
            // Set Start Here sits right after Start Frame (defined just before).
            OfxPropertySetHandle bp;
            gParam->paramDefine(ps, kOfxParamTypePushButton, "setCrankStartHere", &bp);
            gProp->propSetString(bp, kOfxPropLabel, 0, "Set Start Here");
            gProp->propSetString(bp, kOfxParamPropHint, 0,
                                 "Set Start Frame to the current frame. Park on the clip's first frame in your edit.");
            gProp->propSetString(bp, kOfxParamPropParent, 0, "grpCrank");
        }
        if (d.id == P_CRANK) {
            // Apply Crank Preset sits right after the preset list (defined just before).
            OfxPropertySetHandle bp;
            gParam->paramDefine(ps, kOfxParamTypePushButton, "applyCrankPreset", &bp);
            gProp->propSetString(bp, kOfxPropLabel, 0, "Apply Crank Preset");
            gProp->propSetString(bp, kOfxParamPropHint, 0,
                                 "Turn Hand Crank on and set its swing and jolts to the chosen Crank Preset. "
                                 "Normal Speed, Exposure Change and Speed Change are left as they are.");
            gProp->propSetString(bp, kOfxParamPropParent, 0, "grpCrank");
        }
        if (d.id == P_TSHIFT) {
            // Apply Streak Preset sits right after the preset list (defined just before).
            OfxPropertySetHandle bp;
            gParam->paramDefine(ps, kOfxParamTypePushButton, "applyShiftPreset", &bp);
            gProp->propSetString(bp, kOfxPropLabel, 0, "Apply Streak Preset");
            gProp->propSetString(bp, kOfxParamPropHint, 0,
                                 "Set the Shutter Sync controls to the chosen Streak Preset. Direction, Highlight "
                                 "Heat and Into Next Frame are left as they are.");
            gProp->propSetString(bp, kOfxParamPropParent, 0, "grpShift");
        }
        if (d.id == P_FLEN) {
            // Set Cut Here sits right after Cut Frame (defined just before).
            OfxPropertySetHandle bp;
            gParam->paramDefine(ps, kOfxParamTypePushButton, "setCutHere", &bp);
            gProp->propSetString(bp, kOfxPropLabel, 0, "Set Cut Here");
            gProp->propSetString(bp, kOfxParamPropHint, 0,
                                 "Set Cut Frame to the current frame. Park on the last frame of the "
                                 "outgoing clip (run-out) or the first frame of the incoming clip (run-up).");
            gProp->propSetString(bp, kOfxParamPropParent, 0, "grpFlash");
        }
        static const char* const types[] = {kOfxParamTypeDouble, kOfxParamTypeInteger,
                                            kOfxParamTypeChoice, kOfxParamTypeRGB,
                                            kOfxParamTypeBoolean};
        gParam->paramDefine(ps, types[d.type], d.name, &p);
        gProp->propSetString(p, kOfxPropLabel, 0, d.label);
        gProp->propSetString(p, kOfxParamPropHint, 0, d.hint);
        if (d.group) gProp->propSetString(p, kOfxParamPropParent, 0, d.group);
        switch (d.type) {
            case kDbl:
                gProp->propSetDouble(p, kOfxParamPropDefault, 0, d.def[0]);
                gProp->propSetDouble(p, kOfxParamPropMin, 0, d.lo);
                gProp->propSetDouble(p, kOfxParamPropMax, 0, d.hi);
                gProp->propSetDouble(p, kOfxParamPropDisplayMin, 0, d.dlo);
                gProp->propSetDouble(p, kOfxParamPropDisplayMax, 0, d.dhi);
                gProp->propSetDouble(p, kOfxParamPropIncrement, 0, 0.01);
                gProp->propSetInt(p, kOfxParamPropDigits, 0, 2);
                break;
            case kInt:
                gProp->propSetInt(p, kOfxParamPropDefault, 0, int(d.def[0]));
                gProp->propSetInt(p, kOfxParamPropMin, 0, int(d.lo));
                gProp->propSetInt(p, kOfxParamPropMax, 0, int(d.hi));
                gProp->propSetInt(p, kOfxParamPropDisplayMin, 0, int(d.dlo));
                gProp->propSetInt(p, kOfxParamPropDisplayMax, 0, int(d.dhi));
                gProp->propSetInt(p, kOfxParamPropAnimates, 0, 0);
                break;
            case kChoice:
                for (size_t i = 0; i < d.options.size(); ++i)
                    gProp->propSetString(p, kOfxParamPropChoiceOption, int(i), d.options[i]);
                gProp->propSetInt(p, kOfxParamPropDefault, 0, int(d.def[0]));
                gProp->propSetInt(p, kOfxParamPropAnimates, 0, 0);
                break;
            case kRGB:
                gProp->propSetDoubleN(p, kOfxParamPropDefault, 3, d.def);
                break;
            case kBool:
                gProp->propSetInt(p, kOfxParamPropDefault, 0, int(d.def[0]));
                gProp->propSetInt(p, kOfxParamPropAnimates, 0, 0);
                break;
        }
    }
    return kOfxStatOK;
}

// Keep Length sets Fastest itself: grey the control out then (and Start
// Frame, which only True Speed uses, the other way round).
void showCrankControls(Instance* in) {
    if (!in || !in->h[P_CRANKLENGTH]) return;
    int keep = 0;
    gParam->paramGetValue(in->h[P_CRANKLENGTH], &keep);
    auto enable = [&](P id, bool on) {
        OfxPropertySetHandle pp = nullptr;
        if (in->h[id] && gParam->paramGetPropertySet(in->h[id], &pp) == kOfxStatOK && pp)
            gProp->propSetInt(pp, kOfxParamPropEnabled, 0, on ? 1 : 0);
    };
    enable(P_CRANKFAST, keep != 1);
    enable(P_CRANKSTART, keep != 1);
}

OfxStatus createInstance(OfxImageEffectHandle effect) {
    auto* in = new Instance;
    OfxPropertySetHandle props;
    gFx->getPropertySet(effect, &props);
    char* context = nullptr;
    gProp->propGetString(props, kOfxImageEffectPropContext, 0, &context);
    in->transition = context && !std::strcmp(context, kOfxImageEffectContextTransition);
    in->effectProps = props;
    if (in->transition) {
        gFx->clipGetHandle(effect, kOfxImageEffectTransitionSourceFromClipName, &in->from, nullptr);
        gFx->clipGetHandle(effect, kOfxImageEffectTransitionSourceToClipName, &in->to, nullptr);
    } else {
        gFx->clipGetHandle(effect, kOfxImageEffectSimpleSourceClipName, &in->src, nullptr);
    }
    gFx->clipGetHandle(effect, kOfxImageEffectOutputClipName, &in->dst, nullptr);
    OfxParamSetHandle ps;
    gFx->getParamSet(effect, &ps);
    for (const PDef& d : defs())
        if (gParam->paramGetHandle(ps, d.name, &in->h[d.id], nullptr) != kOfxStatOK) in->h[d.id] = nullptr;
    if (in->transition &&
        gParam->paramGetHandle(ps, kOfxImageEffectTransitionParamName, &in->transitionParam, nullptr) != kOfxStatOK)
        in->transitionParam = nullptr;
    gProp->propSetPointer(props, kOfxPropInstanceData, 0, in);
    if (!in->transition) showCrankControls(in);
    return kOfxStatOK;
}

OfxStatus destroyInstance(OfxImageEffectHandle effect) {
    delete getInstance(effect);
    OfxPropertySetHandle props;
    gFx->getPropertySet(effect, &props);
    gProp->propSetPointer(props, kOfxPropInstanceData, 0, nullptr);
    return kOfxStatOK;
}

OfxStatus instanceChanged(OfxImageEffectHandle effect, OfxPropertySetHandle inArgs) {
    char* type = nullptr;
    char* name = nullptr;
    gProp->propGetString(inArgs, kOfxPropType, 0, &type);
    gProp->propGetString(inArgs, kOfxPropName, 0, &name);
    if (!type || !name || std::strcmp(type, kOfxTypeParameter)) return kOfxStatReplyDefault;
    Instance* in = getInstance(effect);
    double t = 0;
    gProp->propGetDouble(inArgs, kOfxPropTime, 0, &t);
    if (!std::strcmp(name, "crankClipLength")) {
        showCrankControls(in);
        return kOfxStatOK;
    }
    if (!std::strcmp(name, "resetCrank")) {
        if (!in) return kOfxStatOK;
        OfxParamSetHandle ps;
        gFx->getParamSet(effect, &ps);
        gParam->paramEditBegin(ps, "Reset Hand Crank");
        for (const PDef& d : defs()) {
            if (!d.group || std::strcmp(d.group, "grpCrank") || !in->h[d.id]) continue;
            if (d.type == kDbl) gParam->paramSetValue(in->h[d.id], d.def[0]);
            else gParam->paramSetValue(in->h[d.id], int(d.def[0]));
        }
        gParam->paramEditEnd(ps);
        showCrankControls(in);
        return kOfxStatOK;
    }
    if (!std::strcmp(name, "applyCrankPreset")) {
        if (!in || !in->h[P_CRANKPRESET]) return kOfxStatOK;
        int which = 0;
        gParam->paramGetValue(in->h[P_CRANKPRESET], &which);
        // slowest, fastest, cycle, randomness, jolts, jolt speed, jolt recovery;
        // one set for each Clip Length. Rough Hand and Wild Hand were matched
        // to two reference clips: how much the brightness changes from frame
        // to frame, how far it jumps, and how often a frame flares, as seen on
        // screen. With True Speed the camera runs slow on average, so the
        // same swing and jolts come round more often on screen: fewer, longer
        // ones give the same look.
        int keep = 0;
        if (in->h[P_CRANKLENGTH]) gParam->paramGetValue(in->h[P_CRANKLENGTH], &keep);
        static const double presets[2][3][7] = {
            {
                {12, 32, 24, 0.5, 0, 6, 3},     // Steady Swing (the defaults)
                {12, 32, 12, 0.5, 1, 4, 2.5},   // Rough Hand: about 17 fps on average, plays 1.4x
                {4, 48, 3, 0.5, 1.5, 3, 1},     // Wild Hand: about 15 fps on average, plays 1.6x
            },
            {
                // Keep Length (Fastest is set from Slowest; given here as it comes out)
                {12, 36, 24, 0.5, 0, 6, 3},     // Steady Swing
                {12, 36, 8, 0.5, 1.5, 4, 2.5},  // Rough Hand
                {8, 40, 3, 0.5, 3.5, 3, 1},     // Wild Hand
            },
        };
        static const P order[7] = {P_CRANKSLOW, P_CRANKFAST, P_CRANKCYCLE, P_CRANKRAND, P_JOLTS, P_JOLTFPS, P_JOLTREC};
        const double* pv = presets[keep == 1 ? 1 : 0][std::min(std::max(which, 0), 2)];
        OfxParamSetHandle ps;
        gFx->getParamSet(effect, &ps);
        gParam->paramEditBegin(ps, "Apply Crank Preset");
        if (in->h[P_CRANK]) gParam->paramSetValue(in->h[P_CRANK], 1);
        for (int i = 0; i < 7; ++i)
            if (in->h[order[i]]) gParam->paramSetValue(in->h[order[i]], pv[i]);
        gParam->paramEditEnd(ps);
        return kOfxStatOK;
    }
    if (!std::strcmp(name, "applyShiftPreset")) {
        if (!in || !in->h[P_TSPRESET]) return kOfxStatOK;
        int which = 0;
        gParam->paramGetValue(in->h[P_TSPRESET], &which);
        // amount, length, falloff, softness, cleanup, ghost, jitter, shake
        static const double presets[4][8] = {
            {0.15, 30, 2.5, 0, 0, 0, 0.3, 0},      // Crisp Lines
            {0.4, 70, 0.3, 0.2, 0.3, 0.15, 0.3, 0}, // Soft Columns
            {0.35, 100, 0.3, 0, 0, 0, 0.5, 1},     // Full Fault
            {0.3, 15, 2.5, 0, 0, 0.6, 1, 2},       // Ghosting
        };
        static const P order[8] = {P_TSHIFT, P_TSLEN, P_TSFALL, P_TSSOFT, P_TSCLEAN, P_TSGHOST, P_TSJIT, P_TSSHAKE};
        const double* v = presets[std::min(std::max(which, 0), 3)];
        OfxParamSetHandle ps;
        gFx->getParamSet(effect, &ps);
        gParam->paramEditBegin(ps, "Apply Streak Preset");
        for (int i = 0; i < 8; ++i)
            if (in->h[order[i]]) gParam->paramSetValue(in->h[order[i]], v[i]);
        gParam->paramEditEnd(ps);
        return kOfxStatOK;
    }
    if (!std::strcmp(name, "setCrankStartHere")) {
        if (in && in->h[P_CRANKSTART]) gParam->paramSetValue(in->h[P_CRANKSTART], int(std::lround(t)));
        return kOfxStatOK;
    }
    if (std::strcmp(name, "setCutHere")) return kOfxStatReplyDefault;
    if (in && in->h[P_CUTFRAME]) gParam->paramSetValue(in->h[P_CUTFRAME], int(std::lround(t)));
    return kOfxStatOK;
}

OfxStatus isIdentity(OfxImageEffectHandle effect, OfxPropertySetHandle inArgs,
                     OfxPropertySetHandle outArgs) {
    Instance* in = getInstance(effect);
    double t = 0;
    gProp->propGetDouble(inArgs, kOfxPropTime, 0, &t);
    const Values vals = readValues(in, t);
    Plan pl = planFor(in, vals, t);
    if (!pl.identity(t) || vals.v[P_DIAG][0] != 0.0 || shiftOn(vals)) return kOfxStatReplyDefault;
    const char* clip = !in->transition ? kOfxImageEffectSimpleSourceClipName
                       : pl.toWeight >= 1.f ? kOfxImageEffectTransitionSourceToClipName
                                            : kOfxImageEffectTransitionSourceFromClipName;
    gProp->propSetString(outArgs, kOfxPropName, 0, clip);
    gProp->propSetDouble(outArgs, kOfxPropTime, 0, t);
    return kOfxStatOK;
}

OfxStatus getFramesNeeded(OfxImageEffectHandle effect, OfxPropertySetHandle inArgs,
                          OfxPropertySetHandle outArgs) {
    Instance* in = getInstance(effect);
    double t = 0;
    gProp->propGetDouble(inArgs, kOfxPropTime, 0, &t);
    const Plan pl = planFor(in, readValues(in, t), t);
    auto range = [&](const char* clip, double s) {
        double r[2] = {std::max(pl.readMin, std::floor(s - pl.blur / 2.0 - 0.5)),
                       std::min(pl.readMax, std::ceil(s + pl.blur / 2.0 + 0.5))};
        r[0] = std::min(r[0], t);
        r[1] = std::max(r[1], t);
        std::string prop = std::string("OfxImageClipPropFrameRange_") + clip;
        gProp->propSetDoubleN(outArgs, prop.c_str(), 2, r);
    };
    if (in->transition) {
        range(kOfxImageEffectTransitionSourceFromClipName, pl.sFrom);
        range(kOfxImageEffectTransitionSourceToClipName, pl.sTo);
    } else {
        range(kOfxImageEffectSimpleSourceClipName, pl.sFrom);
    }
    return kOfxStatOK;
}

// The picture from `clip` at source time `s`, averaged over a `width`-frame
// exposure. Falls back to the frame at `t` if the host can't supply them.
struct FetchStats {
    int asked = 0, got = 0;
    int firstTime = 0;
    bool checked = false, sameAsNow = false;  // host returned frame t for another time?
};

bool gather(OfxImageClipHandle clip, double s, float width, double t, int encoding, bool between,
            flash::Image& out, OfxRectI& bounds, bool& linear, FetchStats* st = nullptr,
            double readMin = -1e18, double readMax = 1e18, bool realFrames = false) {
    linear = false;  // (set when the picture comes back in linear light)
    s = std::min(std::max(s, readMin), readMax);
    if (std::fabs(s - std::round(s)) < 1e-3) s = std::round(s);
    // Real Frames, as film: a frame with little or no extra blur is the
    // nearest real frame, exactly as it was shot. A longer exposure is that
    // frame streaked along its own motion (below). Adding real frames
    // together left gaps where the footage's own shutter was closed (fast
    // edges stepped), and filling in between two frames showed both where
    // the motion was hard to read (see-through, doubled edges).
    const float kSharp = 0.25f;  // extra blur, in frames, below which a frame stays as shot
    if (realFrames && width < kSharp) {
        const std::vector<std::pair<int, float>> taps = flash::blurTaps(s, 0.f);
        flash::FrameBlend blend(encoding);
        bool any = false;
        int w0 = 0, h0 = 0;
        for (const auto& tap : taps) {
            const int k = tap.first;
            if (k < readMin || k > readMax) continue;
            flash::Image im;
            OfxRectI r;
            if (st) {
                if (!st->asked) st->firstTime = k;
                ++st->asked;
            }
            if (!fetch(clip, k, im, r)) continue;
            if (st) ++st->got;
            if (any && (im.w != w0 || im.h != h0)) continue;
            if (!any) {
                bounds = r;
                w0 = im.w;
                h0 = im.h;
            }
            any = true;
            Stopwatch sw(&Times::motion);
            blend.add(std::move(im), tap.second);
        }
        if (any) {
            Stopwatch sw(&Times::motion);
            return blend.finish(out, &linear);
        }
        for (int k = 1; k <= 3; ++k) {  // (couldn't get them: step back toward the current frame)
            const int tt = int(std::lround(s + (t - s) * k / 4.0));
            if (fetch(clip, tt, out, bounds)) return true;
        }
        return fetch(clip, t, out, bounds);
    }
    if (realFrames) {
        // A longer exposure from one real frame (the one nearest its middle),
        // streaked along its own motion, measured toward the frames either
        // side (flash::smearExposure).
        const int k = int(std::lround(s));
        flash::Image mid, before, after;
        OfxRectI rm, rb, ra;
        if (st) {
            st->firstTime = k;
            st->asked += 3;
        }
        if (k >= readMin && k <= readMax && fetch(clip, k, mid, rm)) {
            if (st) ++st->got;
            const bool hb = k - 1 >= readMin && fetch(clip, k - 1, before, rb);
            const bool ha = k + 1 <= readMax && fetch(clip, k + 1, after, ra);
            if (st) st->got += int(hb) + int(ha);
            bounds = rm;
            Stopwatch sw(&Times::motion);
            return flash::smearExposure(std::move(mid), hb ? &before : nullptr, ha ? &after : nullptr, s - k, width,
                                        encoding, out, &linear);
        }
        for (int j = 1; j <= 3; ++j) {  // (couldn't get it: step back toward the current frame)
            const int tt = int(std::lround(s + (t - s) * j / 4.0));
            if (fetch(clip, tt, out, bounds)) return true;
        }
        return fetch(clip, t, out, bounds);
    }
    // Every frame the exposure touches (a real exposure is continuous, so the
    // motion between them is filled in: see flash::Exposure). They are handed
    // over one at a time, so only two are ever held, however long the exposure.
    int k0 = int(std::floor(s + 0.5)), k1 = k0;
    if (width >= 1e-3f) {
        k0 = int(std::floor(s - width / 2.0));
        k1 = int(std::ceil(s + width / 2.0));
    } else if (between) {
        k0 = int(std::floor(s));
        k1 = int(std::ceil(s));
    }
    flash::Exposure ex(s, width, encoding, k1 - k0 + 1, between);
    bool any = false;
    int w0 = 0, h0 = 0;
    for (int k = k0; k <= k1 && ex.needsMore(); ++k) {
        if (k < readMin || k > readMax) continue;
        flash::Image im;
        OfxRectI r;
        if (st) {
            if (!st->asked) st->firstTime = k;
            ++st->asked;
        }
        if (!fetch(clip, k, im, r)) continue;
        if (st) ++st->got;
        if (any && (im.w != w0 || im.h != h0)) continue;
        if (!any) {
            bounds = r;
            w0 = im.w;
            h0 = im.h;
            if (st && st->firstTime != int(std::lround(t))) {
                // Did the host really give us another moment, or just frame t again?
                flash::Image now;
                OfxRectI rn;
                if (fetch(clip, t, now, rn) && now.px.size() == im.px.size()) {
                    st->checked = true;
                    st->sameAsNow = std::memcmp(now.px.data(), im.px.data(), now.px.size() * sizeof(float)) == 0;
                }
            }
        }
        any = true;
        Stopwatch sw(&Times::motion);
        ex.add(std::move(im), k);
    }
    if (!any) {
        // Couldn't get those frames: step back toward the current frame.
        for (int k = 1; k <= 3; ++k) {
            const int tt = int(std::lround(s + (t - s) * k / 4.0));
            if (fetch(clip, tt, out, bounds)) return true;
        }
        return fetch(clip, t, out, bounds);
    }
    Stopwatch sw(&Times::motion);
    return ex.finish(out, &linear);
}

// ---------------------------------------------------------------- diagnostics

// 5x7 bitmap font: each glyph is 7 rows of 5 bits, top row first.
const uint8_t* glyph(char c) {
    struct G { char c; uint8_t r[7]; };
    static const G font[] = {
        {'0', {14, 17, 19, 21, 25, 17, 14}}, {'1', {4, 12, 4, 4, 4, 4, 14}},
        {'2', {14, 17, 1, 2, 4, 8, 31}},     {'3', {30, 1, 1, 14, 1, 1, 30}},
        {'4', {2, 6, 10, 18, 31, 2, 2}},     {'5', {31, 16, 30, 1, 1, 17, 14}},
        {'6', {6, 8, 16, 30, 17, 17, 14}},   {'7', {31, 1, 2, 4, 8, 8, 8}},
        {'8', {14, 17, 17, 14, 17, 17, 14}}, {'9', {14, 17, 17, 15, 1, 2, 12}},
        {'.', {0, 0, 0, 0, 0, 12, 12}},      {'-', {0, 0, 0, 31, 0, 0, 0}},
        {'+', {0, 4, 4, 31, 4, 4, 0}},       {'/', {1, 2, 2, 4, 8, 8, 16}},
        {':', {0, 12, 12, 0, 12, 12, 0}},    {'=', {0, 0, 31, 0, 31, 0, 0}},
        {'(', {2, 4, 8, 8, 8, 4, 2}},        {')', {8, 4, 2, 2, 2, 4, 8}},
        {'A', {14, 17, 17, 31, 17, 17, 17}}, {'B', {30, 17, 17, 30, 17, 17, 30}},
        {'C', {14, 17, 16, 16, 16, 17, 14}}, {'D', {30, 17, 17, 17, 17, 17, 30}},
        {'E', {31, 16, 16, 30, 16, 16, 31}}, {'F', {31, 16, 16, 30, 16, 16, 16}},
        {'G', {14, 17, 16, 23, 17, 17, 15}}, {'H', {17, 17, 17, 31, 17, 17, 17}},
        {'I', {14, 4, 4, 4, 4, 4, 14}},      {'K', {17, 18, 20, 24, 20, 18, 17}},
        {'L', {16, 16, 16, 16, 16, 16, 31}}, {'M', {17, 27, 21, 21, 17, 17, 17}},
        {'N', {17, 25, 21, 19, 17, 17, 17}}, {'O', {14, 17, 17, 17, 17, 17, 14}},
        {'P', {30, 17, 17, 30, 16, 16, 16}}, {'R', {30, 17, 17, 30, 20, 18, 17}},
        {'S', {15, 16, 16, 14, 1, 1, 30}},   {'T', {31, 4, 4, 4, 4, 4, 4}},
        {'U', {17, 17, 17, 17, 17, 17, 14}}, {'V', {17, 17, 17, 17, 17, 10, 4}},
        {'W', {17, 17, 17, 21, 21, 21, 10}}, {'X', {17, 17, 10, 4, 10, 17, 17}},
        {'Y', {17, 17, 10, 4, 4, 4, 4}},
    };
    for (const G& g : font)
        if (g.c == c) return g.r;
    return nullptr;
}

// Draws lines of text, top-left, on a bottom-up RGBA float image.
void drawText(float* data, int rowBytes, const OfxRectI& b, const std::vector<std::string>& lines) {
    const int w = b.x2 - b.x1, h = b.y2 - b.y1;
    const int sc = std::max(2, h / 300);
    const int lineH = 9 * sc, pad = 2 * sc;
    size_t longest = 0;
    for (auto& l : lines) longest = std::max(longest, l.size());
    const int boxW = std::min(w, int(longest) * 6 * sc + 2 * pad);
    const int boxH = std::min(h, int(lines.size()) * lineH + 2 * pad);
    auto px = [&](int x, int yTop) -> float* {  // yTop: rows from the top
        int y = h - 1 - yTop;
        if (x < 0 || x >= w || y < 0 || y >= h) return nullptr;
        return reinterpret_cast<float*>(reinterpret_cast<char*>(data) + std::ptrdiff_t(y) * rowBytes) + size_t(x) * 4;
    };
    for (int y = 0; y < boxH; ++y)
        for (int x = 0; x < boxW; ++x)
            if (float* p = px(x, y)) { p[0] *= 0.25f; p[1] *= 0.25f; p[2] *= 0.25f; p[3] = 1.f; }
    for (size_t li = 0; li < lines.size(); ++li)
        for (size_t ci = 0; ci < lines[li].size(); ++ci) {
            const uint8_t* g = glyph(char(std::toupper((unsigned char)lines[li][ci])));
            if (!g) continue;
            for (int gy = 0; gy < 7; ++gy)
                for (int gx = 0; gx < 5; ++gx) {
                    if (!(g[gy] & (16 >> gx))) continue;
                    for (int sy = 0; sy < sc; ++sy)
                        for (int sx = 0; sx < sc; ++sx)
                            if (float* p = px(pad + int(ci) * 6 * sc + gx * sc + sx, pad + int(li) * lineH + gy * sc + sy)) {
                                p[0] = p[1] = p[2] = 1.f;
                                p[3] = 1.f;
                            }
                }
        }
}

std::string fmt(const char* f, double a) {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, a);
    return buf;
}

OfxStatus render(OfxImageEffectHandle effect, OfxPropertySetHandle inArgs) {
    Instance* in = getInstance(effect);
    if (!in) return kOfxStatErrBadHandle;
    double t = 0;
    OfxRectI win{0, 0, 0, 0};
    double rs[2] = {1, 1};
    gProp->propGetDouble(inArgs, kOfxPropTime, 0, &t);
    gProp->propGetIntN(inArgs, kOfxImageEffectPropRenderWindow, 4, &win.x1);
    gProp->propGetDoubleN(inArgs, kOfxImageEffectPropRenderScale, 2, rs);
    Times times;
    const double renderStart = msNow();
    tTimes = &times;
    struct Unset {  // (however this function ends)
        ~Unset() { tTimes = nullptr; }
    } unset;
    const Values v = readValues(in, t);
    const Plan pl = planFor(in, v, t);
    flash::Look lk = lookFrom(v);

    flash::Image a, b;
    OfxRectI ab{0, 0, 0, 0}, bb{0, 0, 0, 0};
    bool haveA = false, haveB = false, linA = false, linB = false;
    const bool diag = v.v[P_DIAG][0] != 0.0;
    FetchStats sa, sb;
    if (!in->transition) {
        haveA = gather(in->src, pl.sFrom, pl.blur, t, lk.encoding, pl.between, a, ab, linA, diag ? &sa : nullptr,
                       pl.readMin, pl.readMax, pl.realFrames);
    } else {
        if (pl.toWeight < 1.f) haveA = gather(in->from, pl.sFrom, pl.blur, t, lk.encoding, false, a, ab, linA, diag ? &sa : nullptr);
        if (pl.toWeight > 0.f) haveB = gather(in->to, pl.sTo, pl.blur, t, lk.encoding, false, b, bb, linB, diag ? &sb : nullptr);
    }
    if (!haveA && !haveB) return gFx->abort(effect) ? kOfxStatOK : kOfxStatFailed;

    const int width = haveA ? a.w : b.w;
    lk.halationRadius = v.f(P_HALSIZE) / 100.f * float(width);
    const int height = haveA ? a.h : b.h;
    shiftFor(v, int(std::lround(t)), width, height, followStops(v, pl.flashStops, pl.crankStops), lk);
    {
        Stopwatch sw(&Times::look);
        if (haveA) flash::render(a, pl.stops, lk, a, linA);
        if (haveB) flash::render(b, pl.stops, lk, b, linB);
    }
    const double outStart = msNow();
    const float wb = haveA && haveB ? pl.toWeight : (haveB ? 1.f : 0.f);

    OfxPropertySetHandle dh = nullptr;
    if (gFx->clipGetImage(in->dst, t, nullptr, &dh) != kOfxStatOK || !dh) return kOfxStatFailed;
    void* dd = nullptr;
    int drb = 0;
    OfxRectI db;
    gProp->propGetPointer(dh, kOfxImagePropData, 0, &dd);
    gProp->propGetInt(dh, kOfxImagePropRowBytes, 0, &drb);
    gProp->propGetIntN(dh, kOfxImagePropBounds, 4, &db.x1);
    const int x1 = std::max(win.x1, db.x1), x2 = std::min(win.x2, db.x2);
    const int y1 = std::max(win.y1, db.y1), y2 = std::min(win.y2, db.y2);
    auto sample = [](const flash::Image& img, const OfxRectI& r, int x, int y) -> const float* {
        int sx = x - r.x1, sy = y - r.y1;
        if (img.empty() || sx < 0 || sy < 0 || sx >= img.w || sy >= img.h) return nullptr;
        return img.row(sy) + size_t(sx) * 4;
    };
    flash::parallelFor(std::max(0, y2 - y1), [&](int j) {
        const int y = y1 + j;
        float* d = reinterpret_cast<float*>(static_cast<char*>(dd) + std::ptrdiff_t(y - db.y1) * drb) +
                   size_t(x1 - db.x1) * 4;
        for (int x = x1; x < x2; ++x, d += 4) {
            const float* pa = haveA ? sample(a, ab, x, y) : nullptr;
            const float* pb = haveB ? sample(b, bb, x, y) : nullptr;
            for (int k = 0; k < 4; ++k) {
                float va = pa ? pa[k] : 0.f, vb = pb ? pb[k] : 0.f;
                d[k] = va + (vb - va) * wb;
            }
        }
    });
    times.out = msNow() - outStart;
    times.total = msNow() - renderStart;
    tTimes = nullptr;  // (the diagnostics' own work isn't counted)
    if (std::getenv("FILMEXPOSURE_LOG") || std::getenv("FILMFLASH_LOG"))  // trace for testing outside a host
        std::fprintf(stderr,
                     "FFLOG t=%.0f stops=%.3f sFrom=%.3f sTo=%.3f blur=%.3f frames=%d total=%.0f host=%.0f "
                     "copy=%.0f motion=%.0f look=%.0f out=%.0f streak=%.4f follow=%.4f\n",
                     t, pl.stops, pl.sFrom, pl.sTo, pl.blur, times.frames, times.total, times.host, times.copy,
                     times.motion, times.look, times.out, shiftOn(v) ? lk.shiftLength / float(height) : 0.f,
                     followStops(v, pl.flashStops, pl.crankStops));
    if (diag) {
        std::vector<std::string> lines;
        lines.push_back("FILM EXPOSURE " + std::to_string(kVersionMajor) + "." + std::to_string(kVersionMinor) +
                        "   T " + fmt("%.1f", t) + "   FLASH " + fmt("%.2f", pl.stops) + " STOPS");
        if (in->transition) {
            static const char* const src[] = {"NONE - SPEED OFF", "TRANSITION PARAM", "FRAME RANGE"};
            lines.push_back("P " + fmt("%.3f", pl.p) + "   STEP " + fmt("%.4f", pl.dp) + " FROM " + src[pl.dpSource]);
            lines.push_back("RANGE " + fmt("%.0f", pl.rangeLo) + " - " + fmt("%.0f", pl.rangeHi) + "   SPEED NOW " +
                            fmt("%.2f", pl.speedNow) + "X   BLUR " + fmt("%.2f", pl.blur) + " FR");
            lines.push_back("OUT SHOT READS " + fmt("%+.1f", pl.sFrom - t) + " FR   IN SHOT READS " +
                            fmt("%+.1f", pl.sTo - t) + " FR");
            lines.push_back("SPEED-UP WANTS " + fmt("%.0f", pl.wantFrom) + " / " + fmt("%.0f", pl.wantTo) +
                            " HANDLE FR, SCALED X" + fmt("%.2f", pl.scaleFrom) + " / X" + fmt("%.2f", pl.scaleTo));
        } else {
            static const char* const tm[] = {"KEYFRAME", "RUN-OUT AT END OF CLIP", "RUN-UP AT START OF CLIP", "OFF"};
            lines.push_back(std::string("TIMING ") + tm[pl.timing] + "   BLUR " + fmt("%.2f", pl.blur) + " FR");
            if (pl.crankOn)
                lines.push_back(std::string(pl.realFrames ? "REAL FRAMES  " : "IN-BETWEENS  ") + "HAND CRANK AT " +
                                fmt("%.1f", pl.crankFps) + " FPS (" + fmt("%.2f", pl.crankRate) +
                                "X)   EXPOSURE " + fmt("%+.2f", -std::log2(pl.crankRate)) + " STOPS   READS " +
                                fmt("%+.2f", pl.sFrom - t) + " FR");
            if (pl.crankOn && !pl.trueSpeed)
                lines.push_back("KEEP LENGTH   FASTEST SET TO " + fmt("%.1f", pl.crankFastest) + " FPS");
            if (pl.holdFps > 0)
                lines.push_back("HOLDING AT " + fmt("%.1f", pl.holdFps) + " FPS");
            if (pl.trueSpeed)
                lines.push_back("TRUE SPEED X" + fmt("%.2f", 1.0 / std::max(pl.crankMean, 1e-6)) + " FROM FRAME " +
                                fmt("%.0f", pl.crankFrom) +
                                (pl.crankStart >= 0 ? std::string(" (SET)") : std::string(" (START FRAME NOT SET)")) +
                                (pl.heldAtEnd ? std::string("   PAST THE FOOTAGE - HOLDING") : std::string()));
            if (pl.timing == 1 || pl.timing == 2) {
                if (!pl.haveRange) {
                    lines.push_back("NO CLIP RANGE FROM HOST - CANNOT FIND THE CLIP END");
                } else {
                    lines.push_back(pl.cutFrame >= 0 ? "CUT FRAME " + std::to_string(pl.cutFrame) + " (SET)"
                                                     : std::string("CUT FRAME NOT SET - USING THE WHOLE SOURCE CLIP"));
                    lines.push_back("CLIP " + fmt("%.0f", pl.rangeLo) + " - " + fmt("%.0f", pl.rangeHi) + "   FLASH ON " +
                                    fmt("%.0f", pl.regionLo) + " - " + fmt("%.0f", pl.regionHi) + "   SPEED ON " +
                                    fmt("%.0f", pl.speedLo) + " - " + fmt("%.0f", pl.speedHi));
                    lines.push_back("SPEED NOW " + fmt("%.2f", pl.speedNow) + "X   READS " + fmt("%+.1f", pl.sFrom - t) +
                                    " FR   WANTS " + fmt("%.0f", pl.wantFrom) + " HANDLE FR, SCALED X" +
                                    fmt("%.2f", pl.scaleFrom));
                }
            }
        }
        if (shiftOn(v)) {
            static const char* const fol[] = {"NOTHING", "FILM FLASH", "HAND CRANK", "FLASH AND CRANK"};
            const int f = std::min(std::max(int(std::lround(v.v[P_TSFOLLOW][0])), 0), 3);
            lines.push_back("SHUTTER SYNC  STREAKS " + fmt("%.0f", 100.0 * lk.shiftLength / std::max(height, 1)) +
                            "% OF FRAME   FOLLOWS " + fol[f] +
                            (f ? " (" + fmt("%+.2f", followStops(v, pl.flashStops, pl.crankStops)) + " STOPS)"
                               : std::string()));
        }
        auto stat = [&](const char* name, const FetchStats& st) {
            if (!st.asked) return;
            std::string l = std::string(name) + " FRAMES " + std::to_string(st.got) + "/" + std::to_string(st.asked);
            if (st.checked) l += st.sameAsNow ? "   HOST GAVE THE CURRENT FRAME (NO TIME ACCESS)" : "   OTHER TIMES OK";
            lines.push_back(l);
        };
        stat(in->transition ? "OUT SHOT" : "SOURCE", sa);
        stat("IN SHOT", sb);
        auto ms = [](double x) { return std::to_string(int(std::lround(x))); };
        lines.push_back("TIME " + ms(times.total) + " MS AT " + std::to_string(width) + "X" +
                        std::to_string(haveA ? a.h : b.h) + ":  " + std::to_string(times.frames) +
                        " FRAMES FROM HOST " + ms(times.host) + "  COPY " + ms(times.copy) + "  MOTION " +
                        ms(times.motion) + "  LOOK " + ms(times.look) + "  OUT " + ms(times.out));
        drawText(static_cast<float*>(dd), drb, db, lines);
    }
    gFx->clipReleaseImage(dh);
    return kOfxStatOK;
}

OfxStatus mainEntry(const char* action, const void* handle, OfxPropertySetHandle inArgs,
                    OfxPropertySetHandle outArgs) {
    try {
        auto effect = (OfxImageEffectHandle)handle;
        if (!std::strcmp(action, kOfxActionLoad)) return onLoad();
        if (!std::strcmp(action, kOfxActionUnload)) return kOfxStatOK;
        if (!std::strcmp(action, kOfxActionDescribe)) return describe(effect);
        if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext))
            return describeInContext(effect, inArgs);
        if (!std::strcmp(action, kOfxActionCreateInstance)) return createInstance(effect);
        if (!std::strcmp(action, kOfxActionDestroyInstance)) return destroyInstance(effect);
        if (!std::strcmp(action, kOfxActionInstanceChanged)) return instanceChanged(effect, inArgs);
        if (!std::strcmp(action, kOfxImageEffectActionIsIdentity))
            return isIdentity(effect, inArgs, outArgs);
        if (!std::strcmp(action, kOfxImageEffectActionGetFramesNeeded))
            return getFramesNeeded(effect, inArgs, outArgs);
        if (!std::strcmp(action, kOfxImageEffectActionRender)) return render(effect, inArgs);
        return kOfxStatReplyDefault;
    } catch (const std::bad_alloc&) {
        return kOfxStatErrMemory;
    } catch (...) {
        return kOfxStatFailed;
    }
}

void setHost(OfxHost* host) { gHost = host; }

OfxPlugin gPlugin = {kOfxImageEffectPluginApi, 1, kPluginId, kVersionMajor, kVersionMinor, setHost, mainEntry};

}  // namespace

FF_EXPORT int OfxGetNumberOfPlugins(void) { return 1; }
FF_EXPORT OfxPlugin* OfxGetPlugin(int nth) { return nth == 0 ? &gPlugin : nullptr; }
