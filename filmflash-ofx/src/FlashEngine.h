// FlashEngine: host-independent film run-out / run-up flash.
//
// When a film camera slows to a stop (or starts from one) the motor runs
// below speed, so every frame is exposed for longer:
//
//     exposure time = shutter angle / (360 * fps)
//
// and the extra exposure in stops is log2(normal fps / current fps), which
// creeps up and then shoots off as the camera stops. The frames bloom toward
// white the way a negative does: highlights slide into the shoulder instead
// of clipping, shadows go milky, saturation drains, the colour layers drift
// apart a little, and stray light fogs the base and halates around
// highlights.
//
// The tone model works in "odds" space, O = T / (1 - T) for display light T
// in [0, 1). Exposure multiplies O, and fog / halation add to it. Because
// T = O / (1 + O) can never reach 1, nothing clips; each extra stop halves
// the distance left to white. At 0 stops the image is returned unchanged.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace flash {

struct Image {
    int w = 0, h = 0;
    std::vector<float> px;  // RGBA, rows packed
    Image() = default;
    Image(int w_, int h_) : w(w_), h(h_), px(size_t(w_) * h_ * 4, 0.f) {}
    bool empty() const { return w <= 0 || h <= 0; }
    float* row(int y) { return px.data() + size_t(y) * w * 4; }
    const float* row(int y) const { return px.data() + size_t(y) * w * 4; }
};

enum Encoding {
    kRec709 = 0,      // display, gamma 2.4 (Resolve's default timeline)
    kSRGB = 1,        // display, sRGB curve
    kGamma22 = 2,     // display, gamma 2.2
    kLinearDisplay = 3,
    kLinearScene = 4, // scene-referred linear
    kDaVinciIntermediate = 5,
    kCineon = 6,      // Cineon / film-scan log
    // Camera logs (scene-referred):
    kLogC3 = 7,       // ARRI LogC3 (EI 800)
    kLogC4 = 8,       // ARRI LogC4
    kSLog3 = 9,       // Sony S-Log3
    kVLog = 10,       // Panasonic V-Log
    kLog3G10 = 11,    // RED Log3G10
    kAppleLog = 12,   // Apple Log
    kBMDFilmGen5 = 13,  // Blackmagic Film Gen 5
    kHLG = 14,          // Rec.2100 HLG
    kEncodingCount = 15,
};

inline bool isSceneReferred(int enc) {
    return enc >= kLinearScene;
}

// How extra exposure is applied.
enum ExposureMode {
    kFilmNegative = 0,  // odds-space shoulder: rolls into white, never clips
    kGain = 1,          // true stops in linear light (a log offset on log footage);
                        // highlights go wherever the stops take them
    kGamma = 2,         // a gamma lift of the encoded picture: mids rise, whites stay
};

// Encoded value <-> linear light for an encoding.
float toLinear(float v, int encoding);
float fromLinear(float l, int encoding);

struct Look {
    int encoding = kRec709;
    int exposureMode = kFilmNegative;
    float response = 1.f;      // film contrast: how fast the flash builds per stop
    float colourShift = 0.5f;  // layers' differing sensitivity (warm drift)
    float highlightColour[3] = {1.f, 0.95f, 0.84f};  // what the flash burns toward
    float fog = 0.35f;         // base fog: milky, coloured lift of the blacks
    float fogColour[3] = {1.f, 0.62f, 0.32f};
    float halation = 0.4f;     // red glow around bright areas
    float halationRadius = 18.f;  // pixels at the image's current resolution
    float unevenness = 0.f;    // exposure varies across the frame (stops at the edge)
    float angle = 0.f;         // direction of the unevenness / leak, degrees (0 = from the left)
    float leak = 0.f;          // light leak on that edge
    float leakColour[3] = {1.f, 0.35f, 0.1f};
    float sceneCeiling = 6.f;  // scene-referred: stops above mid grey where it tops out
    int upSign = 1;            // +1 if image rows go bottom-up (OFX), -1 if top-down

    // Timing shift: the shutter out of step with the film movement, so the
    // film is still travelling for part of each exposure and bright things
    // streak up or down the frame. All off at 0.
    float shiftAmount = 0.f;      // share of the exposure made while the film moves, 0..1
    float shiftLength = 0.f;      // how far it travels in that time, pixels
    int shiftDirection = 1;       // +1 streaks run up the picture, -1 down, 0 both
    float shiftFalloff = 1.f;     // 0 = even along its length, higher = fades from the light
    float shiftCleanup = 0.f;     // 0 = everything streaks, 1 = only the brightest things
    float shiftGhost = 0.f;       // share of the streak that is a second picture at its far end
    float shiftSoften = 1.f;      // how soft the streaks are across their length, pixels
    float shiftHighlights = 5.f;  // how hot the brightest parts count as, stops over the middle
    bool shiftWrap = true;        // a streak leaving the frame lands on the next frame
    int shiftRoll = 0;            // the whole frame out of register, pixels (+ = up)
};

// True if render() would change the picture at this exposure.
inline bool changesPicture(float stops, const Look& lk) {
    return stops != 0.f || (lk.shiftAmount > 0.f && lk.shiftLength >= 1.f) || lk.shiftRoll != 0;
}

// Runs fn(i) for i in [0, n) across hardware threads.
void parallelFor(int n, const std::function<void(int)>& fn);

// Expose `in` by `stops` extra stops through the film model into `out`.
// `out` may be `in`.
// `inputLinear`: `in` is already in linear light (see Exposure::finish);
// `out` is encoded either way.
void render(const Image& in, float stops, const Look& look, Image& out, bool inputLinear = false);

// Transition envelope: extra stops at transition position p in [0, 1].
struct Envelope {
    float peak = 6.f;       // stops at the cut
    float cut = 0.5f;       // where the outgoing shot hands over to the incoming one
    float hold = 0.f;       // fraction of the transition held at the peak, around the cut
    float runOut = 1.f;     // shape of the build (higher = later, sharper rise)
    float runUp = 3.f;      // shape of the decay (higher = camera gets up to speed faster)
    float flicker = 0.f;    // random frame-to-frame variation, stops
    uint32_t seed = 1;
};
float envelopeStops(const Envelope& e, float p, int frame);

// Camera speed. At 1/k of normal speed the camera records 1/k as many frames
// per real second, so played back normally the action runs k times fast, and
// each exposure (shutter open for longer in real time) smears k times as
// much motion. With the flash tied to speed, k = 2^stops.
struct Speed {
    float speedUp = 1.f;     // 0 = no speed change, 1 = matches the exposure
    float maxSpeed = 6.f;    // cap on how fast the action runs
    float blur = 1.f;        // 0 = no extra motion blur, 1 = matches the exposure
    float shutter = 180.f;   // shutter angle, degrees
    float maxBlur = 6.f;     // cap on the blur, in source frames
};
// How many source frames the action advances per output frame.
float speedFactor(const Speed& s, float stops);
// Extra exposure window in source frames, beyond the shot's own blur.
float blurFrames(const Speed& s, float stops);

// A hand-cranked camera. The operator turns a handle, and the handle never
// turns evenly: the camera runs anywhere between a slowest and a fastest
// speed. A frame taken while it is slow sat behind the open shutter for
// longer, so it is brighter and more blurred; and since the film is shown at
// a steady rate, the action in it runs fast.
//
// The speed is a few slow waves added up, bent so that it swings between the
// two limits. Exposure and blur follow the camera's real speed. The action's
// speed follows it too, but measured against the camera's average speed
// rather than against normal: so the clip keeps its length whatever the
// limits are (a crank that is always slow gives the bright, blurred look
// without also retiming the clip), only a few frames either side of the
// current one are ever needed, and every frame can be worked out on its own.
struct Crank {
    bool on = false;
    float slowest = 12.f;    // frames per second, at the bottom of a swing
    float fastest = 32.f;    // ... and at the top
    float normal = 24.f;     // the speed at which nothing changes (the footage's frame rate)
    float cycle = 24.f;      // frames one slow-fast-slow swing lasts
    float randomness = 0.5f; // 0 = every swing the same, 1 = no two alike
    // Jolts: now and then the hand catches. The camera drops to `joltFps` for
    // about one frame (that frame is brighter, more blurred, and the action
    // in it leaps on) and eases back over `joltRecovery` frames. The time it
    // lost is made up over the next few seconds in the action alone (it runs
    // a little fast; the brightness is left as the swing has it), so the
    // clip still keeps its length. At irregular moments, `jolts` a second on
    // average, each a little different. 0 = none.
    float jolts = 0.f;
    float joltFps = 6.f;
    float joltRecovery = 3.f;
    uint32_t seed = 1;
    // True Speed (keepLength false, the default): the action runs at the
    // camera's real average speed, as a hand gives it: a camera slow on
    // average plays the shot fast and gets through the footage early, one
    // fast on average plays it slow. The action is level with the footage at
    // frame `start` (give or take the swing) and runs on from there.
    // Keep Length: `fastest` is ignored and worked out from `slowest` (and
    // what the jolts lose) so the camera averages exactly normal speed and
    // the shot keeps its length.
    bool keepLength = false;
    // Holds: now and then the hand settles at one speed for a while, then
    // goes back to swinging. `holds` a minute on average, at irregular
    // moments; each at a speed anywhere from Slowest to Fastest (so under or
    // overcranked), lasting about `holdLength` frames on screen (half to
    // twice that). 0 = none. With True Speed a hold changes the shot's
    // timing for good (a slow one gets through the footage faster); with
    // Keep Length its gain or loss is made up in the action afterwards.
    float holds = 0.f;
    float holdLength = 36.f;
    double start = 0.0;
};
// The camera's speed at real time tau, as a multiple of normal (always > 0):
// what a frame's brightness and blur follow.
double crankRate(const Crank& c, double tau);
// How fast the action goes by at tau: the same, plus the making up of the
// time jolts lose. Without jolts, the same as crankRate.
double crankPace(const Crank& c, double tau);
// The real time at which frame n is taken. Within crankReach() of n (with
// True Speed, of start + (n - start) / crankMean()).
double crankTime(const Crank& c, double n);
// The furthest crankTime() ever gets from n, in frames.
double crankReach(const Crank& c);
// The film's average speed, as a multiple of normal, jolts and all (1 with
// Keep Length).
double crankMean(const Crank& c);
// The fastest the swing goes, in frames per second: Fastest, or with Keep
// Length the speed worked out to balance Slowest and the jolts.
double crankFastestUsed(const Crank& c);
// The speed the hand is holding at tau, in frames per second, or 0 when it
// isn't holding.
double crankHoldFps(const Crank& c, double tau);

// Source frames to average for a frame centred at source time `t` with an
// exposure window `width` frames wide (box filter over whole frames).
std::vector<std::pair<int, float>> blurTaps(double t, float width);

// The picture at source time `t`, exposed over `width` frames: a real, continuous
// motion blur. `frames[i]` is the source frame at time `times[i]` (ascending).
// The motion between each pair of frames is estimated and the in-between
// positions are filled in, so fast action smears instead of showing as a
// stack of separate frames. In linear light. The frames are used as working
// space (their contents are destroyed).
void exposeMotion(std::vector<Image>& frames, const std::vector<int>& times, double t, float width,
                  int encoding, Image& out);

// A longer exposure made from ONE real frame, as a long shutter on film would
// record it: the frame streaked along its own motion, for exactly as long
// as the shutter was open. `offset` is where the exposure is centred, in
// frames from this frame (within half a frame), `width` how many frames
// longer than the footage's own it lasts. The motion is measured toward
// `before` and `after` (the neighbouring source frames; either may be
// null). Only the one frame's picture is used, so where the motion is hard
// to read the streak is a little off, never a doubled, see-through image.
// In linear light; with `linear` the result may be left so (*linear says).
// A value that isn't a number doesn't spread.
bool smearExposure(Image&& frame, const Image* before, const Image* after, double offset, float width,
                   int encoding, Image& out, bool* linear = nullptr);

// The same exposure, built up one frame at a time so that only two frames
// and the result are ever in memory, however long the exposure. Feed it the
// frames in time order, then finish().
class Exposure {
public:
    // `frameCount`: about how many frames will be added (sets how finely each
    // gap is filled in). `interpolate`: with no width to speak of, make the
    // in-between picture at `t` instead of taking the nearest frame.
    Exposure(double t, float width, int encoding, int frameCount, bool interpolate);
    ~Exposure();
    void add(Image&& frame, int time);  // a frame of another size is ignored
    bool needsMore() const;             // false once frames past the exposure can't matter
    // False if no frame was added. With `linear`, the result may be left in
    // linear light (for render(), which then skips decoding it): *linear
    // says whether it was.
    bool finish(Image& out, bool* linear = nullptr);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// A longer exposure made of real frames, the way film makes one: each source
// frame the shutter was open for, added in linear light by how long it was
// open for it (blurTaps). No motion is estimated and nothing is warped. Fed
// one frame at a time, so only one frame and the result are ever held. A
// single frame comes back exactly as it was. A value that isn't a number
// adds nothing.
class FrameBlend {
public:
    explicit FrameBlend(int encoding);
    ~FrameBlend();
    void add(Image&& frame, float weight);  // a frame of another size is ignored
    // False if no frame was added. With `linear`, a blend may be left in
    // linear light (*linear says whether it was), as Exposure::finish.
    bool finish(Image& out, bool* linear = nullptr);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// Weighted average of frames in linear light. Weights should sum to 1.
void blendFrames(const std::vector<const Image*>& frames, const std::vector<float>& weights,
                 int encoding, Image& out);

}  // namespace flash
