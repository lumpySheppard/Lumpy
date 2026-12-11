#include "FlashEngine.h"

#include "Encodings.h"

#include <mutex>
#include <exception>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <unordered_map>

namespace flash {

void parallelFor(int n, const std::function<void(int)>& fn) {
    if (n <= 0) return;
    unsigned hw = std::thread::hardware_concurrency();
    int nt = std::max(1, std::min<int>(hw ? int(hw) : 4, n));
    if (nt == 1) {
        for (int i = 0; i < n; ++i) fn(i);
        return;
    }
    // An exception escaping a std::thread ends the whole process (the host
    // with it), so the workers hand the first one back to the caller.
    std::atomic<int> next{0};
    std::exception_ptr error;
    std::mutex errorLock;
    auto worker = [&] {
        try {
            for (int i; (i = next.fetch_add(1)) < n;) fn(i);
        } catch (...) {
            next.store(n);  // stop the others
            std::lock_guard<std::mutex> g(errorLock);
            if (!error) error = std::current_exception();
        }
    };
    std::vector<std::thread> pool;
    try {
        pool.reserve(size_t(nt - 1));
        for (int t = 1; t < nt; ++t) pool.emplace_back(worker);
    } catch (...) {
        // Couldn't start (all) the threads: the ones running, and this one, do the work.
    }
    worker();
    for (auto& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

namespace {

// Encodings live in ../shared/Encodings.h (shared with the other plugins).
using encodings::decode;
using encodings::encode;

inline float smoothstep(float a, float b, float x) {
    float t = std::min(std::max((x - a) / (b - a), 0.f), 1.f);
    return t * t * (3.f - 2.f * t);
}

// Three box blurs ~ a gaussian. In place on a single-channel plane.
void boxBlur(std::vector<float>& p, int w, int h, int r) {
    if (r <= 0) return;
    std::vector<float> tmp(p.size());
    for (int pass = 0; pass < 3; ++pass) {
        parallelFor(h, [&](int y) {
            const float* s = &p[size_t(y) * w];
            float* d = &tmp[size_t(y) * w];
            float acc = 0;
            for (int i = -r; i <= r; ++i) acc += s[std::min(std::max(i, 0), w - 1)];
            for (int x = 0; x < w; ++x) {
                d[x] = acc / float(2 * r + 1);
                acc += s[std::min(x + r + 1, w - 1)] - s[std::max(x - r, 0)];
            }
        });
        parallelFor(w, [&](int x) {
            float acc = 0;
            for (int i = -r; i <= r; ++i) acc += tmp[size_t(std::min(std::max(i, 0), h - 1)) * w + x];
            for (int y = 0; y < h; ++y) {
                p[size_t(y) * w + x] = acc / float(2 * r + 1);
                acc += tmp[size_t(std::min(y + r + 1, h - 1)) * w + x] -
                       tmp[size_t(std::max(y - r, 0)) * w + x];
            }
        });
    }
}

inline uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

}  // namespace

// ------------------------------------------------------------ fast curves
//
// The encodings' curves are powers and logs, and a frame is six million of
// them each way. A table of the curve, read with a straight line between
// entries, is several times quicker and agrees with the formula to better
// than a tenth of a 10-bit code value. Values outside 0..1 (and encodings
// whose curve is the identity) go through the formula.
namespace {

const int kCurveN = 4096;
struct Curve {
    bool fastDecode = false, fastEncode = false;
    std::vector<float> dec;  // decode(i / N)
    std::vector<float> enc;  // encode((i / N)^2): square-root spacing, finer near black
};

const Curve& curveFor(int encoding) {
    static Curve curves[kEncodingCount];
    static std::once_flag once[kEncodingCount];
    const int e = std::min(std::max(encoding, 0), int(kEncodingCount) - 1);
    std::call_once(once[e], [e] {
        Curve& c = curves[e];
        if (e == kLinearDisplay || e == kLinearScene) return;
        c.dec.resize(size_t(kCurveN) + 1);
        for (int i = 0; i <= kCurveN; ++i) c.dec[size_t(i)] = decode(float(i) / kCurveN, e);
        c.fastDecode = true;
        if (!isSceneReferred(e)) {  // display curves: linear 0..1 covers the picture
            c.enc.resize(size_t(kCurveN) + 1);
            for (int i = 0; i <= kCurveN; ++i) {
                const float u = float(i) / kCurveN;
                c.enc[size_t(i)] = encode(u * u, e);
            }
            c.fastEncode = true;
        }
    });
    return curves[e];
}

inline float dec(const Curve& c, float v, int encoding) {
    if (!c.fastDecode || !(v >= 0.f && v <= 1.f)) return decode(v, encoding);
    const float f = v * kCurveN;
    const int i = std::min(int(f), kCurveN - 1);
    return c.dec[size_t(i)] + (c.dec[size_t(i) + 1] - c.dec[size_t(i)]) * (f - float(i));
}

inline float enc(const Curve& c, float l, int encoding) {
    if (!c.fastEncode || !(l >= 0.f && l <= 1.f)) return encode(l, encoding);
    const float f = std::sqrt(l) * kCurveN;
    const int i = std::min(int(f), kCurveN - 1);
    return c.enc[size_t(i)] + (c.enc[size_t(i) + 1] - c.enc[size_t(i)]) * (f - float(i));
}

// Moves the whole picture `roll` rows (wrapping round), in place.
void rollRows(Image& im, int roll) {
    const int w = im.w, h = im.h;
    roll = ((roll % h) + h) % h;
    if (!roll) return;
    const int B = 16;  // columns at a time, so the rows are read in runs
    parallelFor((w + B - 1) / B, [&](int blk) {
        const int x0 = blk * B, nb = std::min(B, w - x0) * 4;
        std::vector<float> col(size_t(h) * nb);
        for (int y = 0; y < h; ++y) std::copy_n(im.row(y) + size_t(x0) * 4, nb, col.data() + size_t(y) * nb);
        for (int y = 0; y < h; ++y)
            std::copy_n(col.data() + size_t(((y - roll) % h + h) % h) * nb, nb, im.row(y) + size_t(x0) * 4);
    });
}

// Timing shift, on the exposure (the RGB of `im`, alpha untouched). For a
// share `amount` of the time the shutter is open the film is still moving,
// so that share of the light is drawn out along the film's travel, `length`
// pixels. The rest of the exposure is sharp.
//   falloff  0 spreads the light evenly along the travel (the film at a
//            steady speed); higher piles it up near where the film stops and
//            fades it with distance. Either way it eases out at the far end.
//   cleanup  keeps the darker parts of the picture from streaking at all.
//   dir      +1 streaks toward higher rows, -1 lower, 0 both.
//   ghost    the share of the moving light that lands in one place, at the far
//            end of the travel (the film waiting there before it moves): a
//            faint second picture instead of a streak.
//   soften   the streaks' softness across the travel, in pixels. Light that
//            strong spreads in the emulsion, so a real streak is a soft column,
//            not a bundle of hairlines.
//   roll     moves the whole frame first.
void timingShift(Image& im, float amount, int length, int dir, float cap, bool wrap, int roll, float falloff,
                 float cleanup, float ghost, float soften) {
    const int w = im.w, h = im.h;
    rollRows(im, roll);
    const int L = std::min(std::max(length, 0), h);
    const float f = L >= 1 ? std::min(std::max(amount, 0.f), 1.f) : 0.f;
    if (f <= 0.f) return;
    const double fall = std::max(double(falloff), 0.0);
    const bool even = fall < 1e-4;
    const double r = even ? 1.0 : std::exp(-fall / L);
    const float gh = std::min(std::max(ghost, 0.f), 1.f);
    const float each = dir == 0 ? 0.5f : 1.f;
    const float ghostGain = f * gh * each;
    // The travel doesn't end at a line: four lengths, the longest the full one.
    const int kTaper = 4;
    int lens[kTaper];
    double tails[kTaper];
    float gains[kTaper];
    for (int j = 0; j < kTaper; ++j) {
        lens[j] = std::max(1, int(std::lround(L * (0.64 + 0.12 * j))));
        tails[j] = even ? 1.0 : std::pow(r, lens[j] + 1);
        const double norm = even ? double(lens[j]) : r * (1.0 - std::pow(r, lens[j])) / (1.0 - r);
        gains[j] = f * (1.f - gh) / float(norm) * each / float(kTaper);
    }
    // Cleanup: how bright (0..1 on the film's curve) a thing must be to streak.
    const float keyLo = 0.9f * std::min(std::max(cleanup, 0.f), 1.f), keyHi = keyLo + 0.25f;
    auto keyOf = [&](const float* c) {
        if (keyLo <= 0.f) return 1.f;
        const float Y = std::max(0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2], 0.f);
        return smoothstep(keyLo, keyHi, Y / (1.f + Y));
    };

    // 1. The light that can streak.
    const int lw = w;
    std::vector<float> layer(size_t(lw) * h * 3);
    // Softness: that light spread sideways, smoothly (a box blur run twice
    // is a tent), before it is drawn out.
    const int soft = std::min(int(std::lround(std::max(soften, 0.f) * 0.5f)), std::max(0, w / 2 - 1));
    parallelFor(h, [&](int y) {
        const float* s = im.row(y);
        float* l = layer.data() + size_t(y) * lw * 3;
        for (int x = 0; x < w; ++x) {
            const float* c = s + size_t(x) * 4;
            const float key = keyOf(c);
            for (int ch = 0; ch < 3; ++ch) l[x * 3 + ch] = std::min(std::max(c[ch], 0.f), cap) * key;
        }
        if (soft < 1) return;
        std::vector<float> tmp(size_t(w) * 3);
        const float norm = 1.f / float(2 * soft + 1);
        for (int pass = 0; pass < 2; ++pass) {
            float* a = pass == 0 ? l : tmp.data();
            float* b = pass == 0 ? tmp.data() : l;
            for (int ch = 0; ch < 3; ++ch) {
                float acc = 0.f;
                for (int i = -soft; i <= soft; ++i) acc += a[std::min(std::max(i, 0), w - 1) * 3 + ch];
                for (int x = 0; x < w; ++x) {
                    b[x * 3 + ch] = acc * norm;
                    acc += a[std::min(x + soft + 1, w - 1) * 3 + ch] - a[std::max(x - soft, 0) * 3 + ch];
                }
            }
        }
    });

    // 2. Draw it out along the travel, a few columns of cells at a time.
    const int B = 16;
    parallelFor((lw + B - 1) / B, [&](int blk) {
        const int c0 = blk * B, nb = std::min(B, lw - c0) * 3;
        std::vector<float> lit(size_t(h) * nb), add(size_t(h) * nb, 0.f);
        std::vector<double> acc(static_cast<size_t>(nb), 0.0);
        for (int y = 0; y < h; ++y)
            std::copy_n(layer.data() + (size_t(y) * lw + c0) * 3, nb, lit.data() + size_t(y) * nb);
        for (int pass = 0; pass < (dir == 0 ? 2 : 1); ++pass) {
            // Walk along the film's travel: i counts rows in that direction.
            const bool rising = dir == 0 ? pass == 0 : dir > 0;
            auto rowOf = [&](int i) { return rising ? i : h - 1 - i; };
            auto src = [&](int i, int k) -> float {
                if (i < 0 || i >= h) {
                    if (!wrap) return 0.f;
                    i = ((i % h) + h) % h;
                }
                return lit[size_t(rowOf(i)) * nb + k];
            };
            for (int j = 0; j < kTaper; ++j) {
                const int Lj = lens[j];
                if (gains[j] <= 0.f) break;
                for (int k = 0; k < nb; ++k) {
                    double a = 0.0, rd = r;
                    for (int d = 1; d <= Lj; ++d, rd *= r) a += rd * src(-d, k);
                    acc[size_t(k)] = a;
                }
                for (int i = 0; i < h; ++i) {
                    float* ad = add.data() + size_t(rowOf(i)) * nb;
                    for (int k = 0; k < nb; ++k) {
                        ad[k] += gains[j] * float(acc[size_t(k)]);
                        acc[size_t(k)] = std::max(0.0, r * (acc[size_t(k)] + src(i, k)) - tails[j] * src(i - Lj, k));
                    }
                }
            }
            if (ghostGain > 0.f) {
                // The ghost: the light that landed while the film waited at the
                // far end of its travel. Not a clean second picture: the film
                // was already easing away, so it is drawn back toward the real
                // one, densest at the far end and thinning over a quarter of
                // the travel. (A clean copy shows every edge in the picture,
                // and the edge of the frame itself, as a hard line.)
                //   ghost(i) = sum over k < L of q^k * light(i - L + k)
                // run from the far end back, which is the stable way round.
                const double sigma = std::max(2.0, 0.25 * L);
                const double q = std::exp(-1.0 / sigma), qL = std::pow(q, L);
                const float gn = ghostGain / float((1.0 - qL) / (1.0 - q));
                std::vector<double> run(static_cast<size_t>(nb), 0.0);
                for (int k = 0; k < nb; ++k) {
                    double a = 0.0, qk = 1.0;
                    for (int j = 0; j < L; ++j, qk *= q) a += qk * src(h - 1 - L + j, k);
                    run[size_t(k)] = a;
                }
                for (int i = h - 1; i >= 0; --i) {
                    float* ad = add.data() + size_t(rowOf(i)) * nb;
                    for (int k = 0; k < nb; ++k) {
                        ad[k] += gn * float(run[size_t(k)]);
                        // step back one row: the window is light(i-1-L) .. light(i-2)
                        run[size_t(k)] = std::max(0.0, src(i - 1 - L, k) + q * (run[size_t(k)] - qL / q * src(i - 1, k)));
                    }
                }
            }
        }
        for (int y = 0; y < h; ++y)
            std::copy_n(add.data() + size_t(y) * nb, nb, layer.data() + (size_t(y) * lw + c0) * 3);
    });

    // 3. The picture, less the light that went into the streaks, plus the
    // streaks. Light is moved, not added: an even area comes out as it went
    // in, and a bright thing on a dark ground gives up that share of itself.
    parallelFor(h, [&](int y) {
        float* o = im.row(y);
        const float* l = layer.data() + size_t(y) * lw * 3;
        for (int x = 0; x < w; ++x, o += 4) {
            const float share = f * keyOf(o);
            for (int ch = 0; ch < 3; ++ch)
                o[ch] += l[x * 3 + ch] - share * std::min(std::max(o[ch], 0.f), cap);
        }
    });
}

}  // namespace

void render(const Image& in, float stops, const Look& lk, Image& out, bool inputLinear) {
    if (in.empty()) {
        if (&out != &in) out = Image(in.w, in.h);
        return;
    }
    // The work is done in `out`: its RGB holds the exposure between passes,
    // so no second full-size picture is needed.
    if (&out != &in) out = in;
    const Curve& cv = curveFor(lk.encoding);
    if (!changesPicture(stops, lk)) {
        if (inputLinear)
            parallelFor(out.h, [&](int y) {
                float* p = out.row(y);
                for (int x = 0; x < out.w * 4; x += 4)
                    for (int c = 0; c < 3; ++c) p[x + c] = enc(cv, p[x + c], lk.encoding);
            });
        return;
    }
    const int w = out.w, h = out.h;
    const bool scene = isSceneReferred(lk.encoding);
    const float W = 0.18f * std::exp2(lk.sceneCeiling);
    // How "on" the flash's side effects are: 0 at no flash, -> 1 as it builds.
    const float kE = stops > 0.f ? 1.f - std::exp2(-stops / 2.f) : 0.f;
    const float pos = std::max(stops, 0.f);
    const float fogAmt = lk.fog * 0.035f * (std::exp2(0.6f * pos) - 1.f);
    const float leakAmt = lk.leak * 0.06f * (std::exp2(0.7f * pos) - 1.f);
    const float bias[3] = {0.12f * lk.colourShift, 0.f, -0.2f * lk.colourShift};
    const float ang = lk.angle * 3.14159265f / 180.f;
    const float dirx = -std::cos(ang), diry = std::sin(ang);  // toward the bright side
    const bool shift = (lk.shiftAmount > 0.f && lk.shiftLength >= 1.f) || lk.shiftRoll != 0;

    // Exposure as a multiplier, per channel: the flash, times the unevenness
    // across the frame (d = -1 .. 1), which comes from a small table.
    const float uneven = lk.unevenness * kE;
    float gainBase[3];
    for (int c = 0; c < 3; ++c) gainBase[c] = std::exp2(lk.response * stops * (1.f + bias[c]));
    const int kD = 1024;
    std::vector<float> gainD;
    if (uneven != 0.f) {
        gainD.resize(size_t(kD + 1) * 3);
        for (int i = 0; i <= kD; ++i)
            for (int c = 0; c < 3; ++c)
                gainD[size_t(i) * 3 + c] = std::exp2(lk.response * uneven * (1.f + bias[c]) * (float(i) / kD * 2.f - 1.f));
    }
    // (Gamma mode bends the encoded value itself, so it needs the stops.)
    const bool gammaMode = lk.exposureMode == kGamma;
    const bool film = lk.exposureMode == kFilmNegative;
    const bool screenAdd = gammaMode && !scene;
    // Scene-referred film: the last pass needs each pixel's exposure before
    // the flash. Without a timing shift it can be worked back out; a shift
    // mixes pixels, so then it is kept.
    std::vector<float> O0(scene && film && shift ? size_t(w) * h * 3 : 0);

    auto geometry = [&](int x, int y, float& d, float& leakW) {
        const float vy = lk.upSign > 0 ? ((y + 0.5f) / h - 0.5f) * 2.f : (0.5f - (y + 0.5f) / h) * 2.f;
        const float vx = ((x + 0.5f) / w - 0.5f) * 2.f;
        d = std::min(std::max(vx * dirx + vy * diry, -1.f), 1.f);
        leakW = leakAmt > 0.f ? smoothstep(0.25f, 1.05f, d) : 0.f;
    };
    auto gainAt = [&](float d, float g[3]) {
        if (gainD.empty()) {
            g[0] = gainBase[0]; g[1] = gainBase[1]; g[2] = gainBase[2];
            return;
        }
        const float fi = (d + 1.f) * 0.5f * kD;
        const int i = std::min(int(fi), kD - 1);
        const float t = fi - float(i);
        for (int c = 0; c < 3; ++c) {
            const float a = gainD[size_t(i) * 3 + c], b = gainD[size_t(i) * 3 + 3 + c];
            g[c] = gainBase[c] * (a + (b - a) * t);
        }
    };

    // Pass 1: exposure + fog + leak in odds space, into the picture's RGB.
    parallelFor(h, [&](int y) {
        float* p = out.row(y);
        for (int x = 0; x < w; ++x, p += 4) {
            float d, leakW, g[3];
            geometry(x, y, d, leakW);
            gainAt(d, g);
            for (int c = 0; c < 3; ++c) {
                float o;
                if (film) {
                    const float l = inputLinear ? p[c] : dec(cv, p[c], lk.encoding);
                    if (scene) {
                        o = std::max(l, 0.f) / W;
                        if (!O0.empty()) O0[(size_t(y) * w + x) * 3 + c] = o;
                    } else {
                        float t = std::min(std::max(l, 0.f), 0.99995f);
                        o = t / (1.f - t);
                    }
                    o *= g[c];
                } else if (lk.exposureMode == kGain) {
                    // Straight stops in linear light (unit = scene white W, or display 1).
                    o = (inputLinear ? p[c] : dec(cv, p[c], lk.encoding)) / (scene ? W : 1.f) * g[c];
                } else {
                    // Gamma on the encoded value: 1 stop ~ a gamma of 2^-0.35.
                    const float ec = lk.response * (stops + uneven * d) * (1.f + bias[c]);
                    float v = std::max(inputLinear ? encode(p[c], lk.encoding) : p[c], 0.f);
                    o = decode(std::pow(v, std::exp2(-0.35f * ec)), lk.encoding) / (scene ? W : 1.f);
                }
                const float add = fogAmt * lk.fogColour[c] + leakAmt * leakW * lk.leakColour[c];
                // Gamma on a display encoding keeps whites put: screen the light in.
                p[c] = screenAdd ? 1.f - (1.f - std::min(o, 1.f)) * (1.f - std::min(add, 1.f)) : o + add;
            }
        }
    });

    if (shift)
        timingShift(out, lk.shiftAmount, int(std::lround(lk.shiftLength)), lk.shiftDirection * lk.upSign,
                    std::exp2(lk.shiftHighlights), lk.shiftWrap, lk.shiftRoll * lk.upSign, lk.shiftFalloff,
                    lk.shiftCleanup, lk.shiftGhost, lk.shiftSoften);

    // Pass 2: halation. Bright areas (past the middle of the curve) bloom
    // through the base and come back mostly in the red layer.
    std::vector<float> halo;
    int hs = 4, hw = 0, hh = 0;
    // Film: past the middle of the curve (odds 1). Linear modes: half of white.
    const float halThreshold = film ? 1.f : 0.5f;
    if (lk.halation > 0.f && kE > 0.f && lk.halationRadius > 0.f) {
        hw = (w + hs - 1) / hs;
        hh = (h + hs - 1) / hs;
        halo.assign(size_t(hw) * hh, 0.f);
        parallelFor(hh, [&](int by) {
            for (int bx = 0; bx < hw; ++bx) {
                float acc = 0;
                int n = 0;
                for (int y = by * hs; y < std::min(h, by * hs + hs); ++y)
                    for (int x = bx * hs; x < std::min(w, bx * hs + hs); ++x, ++n) {
                        const float* o = out.row(y) + size_t(x) * 4;
                        float lum = 0.2126f * o[0] + 0.7152f * o[1] + 0.0722f * o[2];
                        acc += std::min(std::max(lum - halThreshold, 0.f), 40.f);
                    }
                halo[size_t(by) * hw + bx] = n ? acc / n : 0.f;
            }
        });
        boxBlur(halo, hw, hh, std::max(1, int(std::lround(lk.halationRadius / hs / 1.7f))));
    }
    const float halCol[3] = {1.f, 0.3f, 0.07f};
    const float halAmt = lk.halation * 0.3f * kE;

    // Pass 3: back through the curve, toward the highlight colour, re-encode.
    parallelFor(h, [&](int y) {
        float* dst = out.row(y);
        float hy = (y + 0.5f) / hs - 0.5f;
        for (int x = 0; x < w; ++x) {
            float hv = 0.f;
            if (!halo.empty()) {
                float hx = (x + 0.5f) / hs - 0.5f;
                float cx = std::min(std::max(hx, 0.f), float(hw - 1));
                float cy = std::min(std::max(hy, 0.f), float(hh - 1));
                int x0 = int(cx), y0 = int(cy);
                int x1 = std::min(x0 + 1, hw - 1), y1 = std::min(y0 + 1, hh - 1);
                float tx = cx - x0, ty = cy - y0;
                float a = halo[size_t(y0) * hw + x0], b = halo[size_t(y0) * hw + x1];
                float c = halo[size_t(y1) * hw + x0], d = halo[size_t(y1) * hw + x1];
                hv = (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
            }
            float g[3] = {1.f, 1.f, 1.f}, d0 = 0.f, leakW = 0.f;
            const bool needO0 = scene && film;
            if (needO0 && O0.empty()) {
                geometry(x, y, d0, leakW);
                gainAt(d0, g);
            }
            for (int c = 0; c < 3; ++c) {
                const float oc = dst[x * 4 + c];
                const float hadd = halAmt * hv * halCol[c];
                float o = screenAdd ? 1.f - (1.f - oc) * (1.f - std::min(hadd, 1.f)) : oc + hadd;
                if (!film) {
                    // No shoulder: linear light out, as far as the stops go.
                    dst[x * 4 + c] = enc(cv, o * (scene ? W : 1.f), lk.encoding);
                    continue;
                }
                o = std::max(o, 0.f);
                float t = o / (1.f + o);  // the shoulder: never reaches 1
                // Near the top the flash burns toward the stock's highlight colour.
                float tint = 1.f - kE * t * t * (1.f - lk.highlightColour[c]);
                float l;
                if (scene) {
                    // The exposure before the flash: kept, or worked back out
                    // of what pass 1 made of it.
                    float o0;
                    if (!O0.empty()) {
                        o0 = O0[(size_t(y) * w + x) * 3 + c];
                    } else {
                        const float add = fogAmt * lk.fogColour[c] + leakAmt * leakW * lk.leakColour[c];
                        o0 = std::max((oc - add) / g[c], 0.f);
                    }
                    l = W * (1.f + o0) * t * tint;  // equals the input when nothing changed
                } else {
                    l = t * tint;
                }
                dst[x * 4 + c] = enc(cv, l, lk.encoding);
            }
        }
    });
}

float envelopeStops(const Envelope& e, float p, int frame) {
    p = std::min(std::max(p, 0.f), 1.f);
    const float c = std::min(std::max(e.cut, 0.001f), 0.999f);
    const float hh = std::max(e.hold, 0.f) * 0.5f;
    float u;
    if (std::fabs(p - c) <= hh) {
        u = 1.f;
    } else if (p < c) {
        float span = c - hh;
        u = span > 0.f ? std::pow(std::min(std::max(p / span, 0.f), 1.f), std::max(e.runOut, 0.05f)) : 1.f;
    } else {
        float span = 1.f - c - hh;
        u = span > 0.f ? std::pow(std::min(std::max((1.f - p) / span, 0.f), 1.f), std::max(e.runUp, 0.05f)) : 1.f;
    }
    // Camera speed falls from full to 2^-peak of full; exposure follows 1/speed.
    const float r = std::exp2(-std::max(e.peak, 0.f));
    float stops = -std::log2(1.f - (1.f - r) * u);
    if (e.flicker > 0.f && u > 0.f) {
        uint64_t hsh = mix64(mix64(e.seed) ^ uint64_t(int64_t(frame) + (int64_t(1) << 40)));
        float rr = float(hsh >> 40) / 16777216.f * 2.f - 1.f;
        stops += e.flicker * rr * std::min(1.f, u * 2.f);
    }
    return std::max(stops, 0.f);
}

float toLinear(float v, int encoding) { return decode(v, encoding); }
float fromLinear(float l, int encoding) { return encode(l, encoding); }

float speedFactor(const Speed& s, float stops) {
    if (s.speedUp <= 0.f || stops <= 0.f) return 1.f;
    return std::min(std::max(s.maxSpeed, 1.f), std::exp2(s.speedUp * stops));
}

float blurFrames(const Speed& s, float stops) {
    if (s.blur <= 0.f || stops <= 0.f || s.maxBlur <= 0.f) return 0.f;
    float w = (s.shutter / 360.f) * (std::exp2(s.blur * stops) - 1.f);
    return std::min(w, s.maxBlur);
}

std::vector<std::pair<int, float>> blurTaps(double t, float width) {
    std::vector<std::pair<int, float>> taps;
    if (width < 1e-3f) {
        taps.emplace_back(int(std::floor(t + 0.5)), 1.f);
        return taps;
    }
    const double a = t - width / 2.0, b = t + width / 2.0;
    double total = 0;
    for (int k = int(std::floor(a + 0.5)); k <= int(std::ceil(b - 0.5)); ++k) {
        double ov = std::min(k + 0.5, b) - std::max(k - 0.5, a);
        if (ov <= 0) continue;
        taps.emplace_back(k, float(ov));
        total += ov;
    }
    for (auto& tp : taps) tp.second = float(tp.second / total);
    return taps;
}

// ------------------------------------------------------------ motion blur

namespace {

// A smooth motion field from A to B on a coarse grid, in full-resolution
// pixels: the thing at p in A is at p + v(p) in B.
struct Flow {
    int gw = 0, gh = 0;  // grid nodes
    float step = 1.f;    // full-resolution pixels between nodes
    std::vector<float> vx, vy;
    float maxMove = 0.f;  // about the largest movement, in pixels
    void at(float x, float y, float& ox, float& oy) const {
        const float fx = std::min(std::max(x / step, 0.f), float(gw - 1));
        const float fy = std::min(std::max(y / step, 0.f), float(gh - 1));
        const int x0 = std::min(int(fx), gw - 2 < 0 ? 0 : gw - 2), y0 = std::min(int(fy), gh - 2 < 0 ? 0 : gh - 2);
        const int x1 = std::min(x0 + 1, gw - 1), y1 = std::min(y0 + 1, gh - 1);
        const float tx = fx - x0, ty = fy - y0;
        auto mix = [&](const std::vector<float>& a) {
            const float top = a[size_t(y0) * gw + x0] + (a[size_t(y0) * gw + x1] - a[size_t(y0) * gw + x0]) * tx;
            const float bot = a[size_t(y1) * gw + x0] + (a[size_t(y1) * gw + x1] - a[size_t(y1) * gw + x0]) * tx;
            return top + (bot - top) * ty;
        };
        ox = mix(vx);
        oy = mix(vy);
    }
};

struct Gray {
    int w = 0, h = 0;
    std::vector<float> v;
    float at(int x, int y) const {
        x = std::min(std::max(x, 0), w - 1);
        y = std::min(std::max(y, 0), h - 1);
        return v[size_t(y) * w + x];
    }
};

// Luma (as encoded, which is roughly how it looks), shrunk by `f`.
Gray shrink(const Image& im, int f) {
    Gray g;
    g.w = std::max(1, im.w / f);
    g.h = std::max(1, im.h / f);
    g.v.resize(size_t(g.w) * g.h);
    parallelFor(g.h, [&](int y) {
        for (int x = 0; x < g.w; ++x) {
            float acc = 0.f;
            int n = 0;
            for (int j = 0; j < f; ++j) {
                const int yy = y * f + j;
                if (yy >= im.h) break;
                const float* row = im.row(yy);
                for (int i = 0; i < f; ++i) {
                    const int xx = x * f + i;
                    if (xx >= im.w) break;
                    const float* p = row + size_t(xx) * 4;
                    acc += std::min(std::max(0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2], 0.f), 2.f);
                    ++n;
                }
            }
            g.v[size_t(y) * g.w + x] = n ? acc / n : 0.f;
        }
    });
    return g;
}

Gray halve(const Gray& a) {
    Gray g;
    g.w = std::max(1, a.w / 2);
    g.h = std::max(1, a.h / 2);
    g.v.resize(size_t(g.w) * g.h);
    for (int y = 0; y < g.h; ++y)
        for (int x = 0; x < g.w; ++x)
            g.v[size_t(y) * g.w + x] =
                0.25f * (a.at(2 * x, 2 * y) + a.at(2 * x + 1, 2 * y) + a.at(2 * x, 2 * y + 1) + a.at(2 * x + 1, 2 * y + 1));
    return g;
}

// Block matching, coarse to fine: a vector every `kNode` pixels of the small
// picture, each found by comparing a block around the node. A pull toward the
// neighbourhood's motion keeps featureless areas from wandering, and the
// field is median-filtered and smoothed at each level.
const int kNode = 4, kHalfBlock = 5;

// A frame's small grey pictures, finest first. A fraction of the frame's size.
struct Pyramid {
    int shrinkBy = 1;
    std::vector<Gray> lv;
};

Pyramid pyramidOf(const Image& im) {
    Pyramid p;
    p.shrinkBy = std::max(1, int(std::lround(std::max(im.w, im.h) / 480.0)));
    p.lv.push_back(shrink(im, p.shrinkBy));
    while (p.lv.size() < 4 && std::min(p.lv.back().w, p.lv.back().h) >= 48) p.lv.push_back(halve(p.lv.back()));
    return p;
}

Flow estimateFlow(const Pyramid& A, const Pyramid& B) {
    const int shrinkBy = A.shrinkBy;
    const std::vector<Gray>& pa = A.lv;
    const std::vector<Gray>& pb = B.lv;
    std::vector<float> vx, vy;  // vectors at the level being worked on, in its pixels
    int gw = 0, gh = 0;
    for (int lv = int(pa.size()) - 1; lv >= 0; --lv) {
        const Gray& a = pa[size_t(lv)];
        const Gray& b = pb[size_t(lv)];
        const int nw = (a.w + kNode - 1) / kNode + 1, nh = (a.h + kNode - 1) / kNode + 1;
        // Start from the coarser level's field, twice as big.
        std::vector<float> px(size_t(nw) * nh, 0.f), py(size_t(nw) * nh, 0.f);
        if (gw > 0) {
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw; ++x) {
                    const float fx = std::min(x * 0.5f, float(gw - 1)), fy = std::min(y * 0.5f, float(gh - 1));
                    const int x0 = std::min(int(fx), std::max(gw - 2, 0)), y0 = std::min(int(fy), std::max(gh - 2, 0));
                    const int x1 = std::min(x0 + 1, gw - 1), y1 = std::min(y0 + 1, gh - 1);
                    const float tx = fx - x0, ty = fy - y0;
                    auto mix = [&](const std::vector<float>& v) {
                        const float top = v[size_t(y0) * gw + x0] + (v[size_t(y0) * gw + x1] - v[size_t(y0) * gw + x0]) * tx;
                        const float bot = v[size_t(y1) * gw + x0] + (v[size_t(y1) * gw + x1] - v[size_t(y1) * gw + x0]) * tx;
                        return 2.f * (top + (bot - top) * ty);
                    };
                    px[size_t(y) * nw + x] = mix(vx);
                    py[size_t(y) * nw + x] = mix(vy);
                }
        }
        const int range = gw > 0 ? 2 : 6;  // the coarsest level looks furthest
        std::vector<float> nx(px.size()), ny(py.size());
        parallelFor(nh, [&](int gy) {
            for (int gx = 0; gx < nw; ++gx) {
                const int cx = std::min(gx * kNode, a.w - 1), cy = std::min(gy * kNode, a.h - 1);
                const float p0x = px[size_t(gy) * nw + gx], p0y = py[size_t(gy) * nw + gx];
                const int bx = int(std::lround(p0x)), by = int(std::lround(p0y));
                float best = 1e30f;
                int bestX = bx, bestY = by;
                for (int dy = -range; dy <= range; ++dy)
                    for (int dx = -range; dx <= range; ++dx) {
                        const int ux = bx + dx, uy = by + dy;
                        float sad = 0.f;
                        // (Blocks wholly inside both pictures skip the edge checks.)
                        const bool inside = cx - kHalfBlock >= 0 && cy - kHalfBlock >= 0 && cx + kHalfBlock < a.w &&
                                            cy + kHalfBlock < a.h && cx + ux - kHalfBlock >= 0 &&
                                            cy + uy - kHalfBlock >= 0 && cx + ux + kHalfBlock < b.w &&
                                            cy + uy + kHalfBlock < b.h;
                        for (int j = -kHalfBlock; j <= kHalfBlock && sad < best; ++j) {
                            if (inside) {
                                const float* ra = a.v.data() + size_t(cy + j) * a.w + cx - kHalfBlock;
                                const float* rb = b.v.data() + size_t(cy + j + uy) * b.w + cx + ux - kHalfBlock;
                                float row = 0.f;
                                for (int i = 0; i <= 2 * kHalfBlock; ++i) row += std::fabs(ra[i] - rb[i]);
                                sad += row;
                            } else {
                                for (int i = -kHalfBlock; i <= kHalfBlock; ++i)
                                    sad += std::fabs(a.at(cx + i, cy + j) - b.at(cx + i + ux, cy + j + uy));
                            }
                        }
                        // Prefer the expected motion when the picture can't tell.
                        sad += 0.012f * float((2 * kHalfBlock + 1) * (2 * kHalfBlock + 1)) *
                               std::sqrt(float(dx * dx + dy * dy));
                        if (sad < best) {
                            best = sad;
                            bestX = ux;
                            bestY = uy;
                        }
                    }
                nx[size_t(gy) * nw + gx] = float(bestX);
                ny[size_t(gy) * nw + gx] = float(bestY);
            }
        });
        // Median of the 3x3 neighbourhood, then a light blur: a smooth field.
        auto tidy = [&](std::vector<float>& v) {
            std::vector<float> m(v.size());
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw; ++x) {
                    float n9[9];
                    int k = 0;
                    for (int j = -1; j <= 1; ++j)
                        for (int i = -1; i <= 1; ++i)
                            n9[k++] = v[size_t(std::min(std::max(y + j, 0), nh - 1)) * nw + std::min(std::max(x + i, 0), nw - 1)];
                    std::nth_element(n9, n9 + 4, n9 + 9);
                    m[size_t(y) * nw + x] = n9[4];
                }
            for (int pass = 0; pass < 2; ++pass) {
                for (int y = 0; y < nh; ++y)
                    for (int x = 0; x < nw; ++x) {
                        float acc = 0.f;
                        for (int j = -1; j <= 1; ++j)
                            for (int i = -1; i <= 1; ++i)
                                acc += m[size_t(std::min(std::max(y + j, 0), nh - 1)) * nw + std::min(std::max(x + i, 0), nw - 1)];
                        v[size_t(y) * nw + x] = acc / 9.f;
                    }
                m = v;
            }
        };
        tidy(nx);
        tidy(ny);
        vx.swap(nx);
        vy.swap(ny);
        gw = nw;
        gh = nh;
    }
    Flow f;
    f.gw = gw;
    f.gh = gh;
    f.step = float(kNode * shrinkBy);
    f.vx.resize(vx.size());
    f.vy.resize(vy.size());
    std::vector<float> mags(vx.size());
    for (size_t i = 0; i < vx.size(); ++i) {
        f.vx[i] = vx[i] * shrinkBy;
        f.vy[i] = vy[i] * shrinkBy;
        mags[i] = std::sqrt(f.vx[i] * f.vx[i] + f.vy[i] * f.vy[i]);
    }
    if (!mags.empty()) {
        const size_t k = mags.size() * 98 / 100;
        std::nth_element(mags.begin(), mags.begin() + std::ptrdiff_t(k), mags.end());
        f.maxMove = mags[k];
    }
    return f;
}

// Bilinear sample of an RGBA image, clamped at the edges.
inline void sampleRGBA(const Image& im, float x, float y, float* o) {
    x = std::min(std::max(x, 0.f), float(im.w - 1));
    y = std::min(std::max(y, 0.f), float(im.h - 1));
    const int x0 = std::min(int(x), std::max(im.w - 2, 0)), y0 = std::min(int(y), std::max(im.h - 2, 0));
    const int x1 = std::min(x0 + 1, im.w - 1), y1 = std::min(y0 + 1, im.h - 1);
    const float tx = x - x0, ty = y - y0;
    const float* a = im.row(y0) + size_t(x0) * 4;
    const float* b = im.row(y0) + size_t(x1) * 4;
    const float* c = im.row(y1) + size_t(x0) * 4;
    const float* d = im.row(y1) + size_t(x1) * 4;
    for (int k = 0; k < 4; ++k) {
        const float top = a[k] + (b[k] - a[k]) * tx, bot = c[k] + (d[k] - c[k]) * tx;
        o[k] = top + (bot - top) * ty;
    }
}

}  // namespace

// ------------------------------------------------------------ Exposure

struct Exposure::Impl {
    double t = 0;
    float width = 0;
    int encoding = 0;
    int mostSamples = 48;  // in-between positions per gap, at most
    bool point = false;    // no width: one in-between picture at t
    bool nearestOnly = false;
    double a = 0, b = 0;   // the exposure, in source time
    bool first = true, done = false;
    int w = 0, h = 0;
    Image prev;            // the last frame added (linear light once it has been used)
    int prevTime = 0;
    bool prevLinear = false;
    Pyramid prevPyr;
    Image res;             // light gathered so far, linear
    double total = 0;      // ... over this much of the exposure
    Image early;           // the answer, when one frame settles it

    void toLinear(Image& f) {
        const Curve& cv = curveFor(encoding);
        parallelFor(f.h, [&](int y) {
            float* p = f.row(y);
            for (int x = 0; x < f.w * 4; x += 4)
                for (int c = 0; c < 3; ++c) p[x + c] = dec(cv, p[x + c], encoding);
        });
    }

    // Bilinear sample; the same as sampleRGBA, without the edge checks when
    // the point is inside the picture (nearly always).
    static inline void sample(const Image& im, float x, float y, float* o) {
        if (x >= 0.f && y >= 0.f && x < float(im.w - 1) && y < float(im.h - 1)) {
            const int x0 = int(x), y0 = int(y);
            const float tx = x - float(x0), ty = y - float(y0);
            const float* a = im.px.data() + (size_t(y0) * im.w + x0) * 4;
            const float* c = a + size_t(im.w) * 4;
            for (int k = 0; k < 4; ++k) {
                const float top = a[k] + (a[4 + k] - a[k]) * tx, bot = c[k] + (c[4 + k] - c[k]) * tx;
                o[k] = top + (bot - top) * ty;
            }
        } else {
            sampleRGBA(im, x, y, o);
        }
    }

    // Adds the part lo..hi (0..1) of the way from A to B, with weight `wgt`.
    // A pixel's own number, for the offsets in gatherSpan (and the frame's).
    static inline uint32_t hashPixel(uint32_t x, uint32_t y, uint32_t seed) {
        uint32_t h = seed ^ (x * 0x8DA6B343u) ^ (y * 0xD8163841u);
        h ^= h >> 16;
        h *= 0x7FEB352Du;
        h ^= h >> 15;
        h *= 0x846CA68Bu;
        h ^= h >> 16;
        return h;
    }
    void gatherSpan(const Image& A, const Image& B, const Flow& flow, float lo, float hi, double wgt) {
        const uint32_t seed = uint32_t(int64_t(std::floor(t * 64.0)) & 0xFFFFFFFF);  // (the exposure's moment)
        if (res.empty()) res = Image(w, h);
        const int most = std::min(std::max(int(std::ceil(flow.maxMove * (hi - lo) / 1.5f)), 1), mostSamples);
        const int gw = flow.gw, gh = flow.gh;
        const float inv = 1.f / flow.step;
        parallelFor(h, [&](int y) {
            float* d = res.row(y);
            const float* pa = A.row(y);
            const float* pb = B.row(y);
            // The motion along this row: between two rows of the grid first,
            // then along the row as it goes.
            const float fy = std::min(std::max(float(y) * inv, 0.f), float(gh - 1));
            const int gy0 = std::min(int(fy), std::max(gh - 2, 0)), gy1 = std::min(gy0 + 1, gh - 1);
            const float ty = fy - float(gy0);
            std::vector<float> rvx(static_cast<size_t>(gw)), rvy(static_cast<size_t>(gw));
            for (int i = 0; i < gw; ++i) {
                const float ax = flow.vx[size_t(gy0) * gw + i], ay = flow.vy[size_t(gy0) * gw + i];
                rvx[size_t(i)] = ax + (flow.vx[size_t(gy1) * gw + i] - ax) * ty;
                rvy[size_t(i)] = ay + (flow.vy[size_t(gy1) * gw + i] - ay) * ty;
            }
            for (int x = 0; x < w; ++x) {
                const float fx = std::min(std::max(float(x) * inv, 0.f), float(gw - 1));
                const int gx0 = std::min(int(fx), std::max(gw - 2, 0)), gx1 = std::min(gx0 + 1, gw - 1);
                const float tx = fx - float(gx0);
                const float vx = rvx[size_t(gx0)] + (rvx[size_t(gx1)] - rvx[size_t(gx0)]) * tx;
                const float vy = rvy[size_t(gx0)] + (rvy[size_t(gx1)] - rvy[size_t(gx0)]) * tx;
                const float move = std::fabs(vx) + std::fabs(vy);
                float acc[4] = {0, 0, 0, 0};
                if (move < 0.05f) {
                    // Nothing moving here: the plain blend of the two frames.
                    const float s = 0.5f * (lo + hi);
                    for (int k = 0; k < 4; ++k) acc[k] = pa[x * 4 + k] + (pb[x * 4 + k] - pa[x * 4 + k]) * s;
                } else {
                    // In-between positions about a pixel apart: as many as
                    // the fastest thing in the frame needs at most, fewer
                    // where little moves.
                    const int n = std::min(std::max(int(std::ceil(std::sqrt(vx * vx + vy * vy) * (hi - lo))), 1), most);
                    // Each pixel takes its positions at its own small offsets
                    // within their steps (n > 1 only): spaced the same for
                    // every pixel, a fast-moving edge comes out as a stack of
                    // copies, stepped; offset, the steps become a fine grain
                    // along the smear, as on film. Fixed for the frame.
                    const uint32_t px0 = hashPixel(uint32_t(x), uint32_t(y), seed);
                    for (int q = 0; q < n; ++q) {
                        // The picture a fraction s of the way from A to B: what
                        // was s*v back in A, and what will be (1-s)*v on in B.
                        const float off = n > 1 ? float((px0 ^ (uint32_t(q) * 0x9E3779B9u)) * 0x85EBCA6Bu >> 8) * (1.f / 16777216.f) : 0.5f;
                        const float s = lo + (hi - lo) * (float(q) + off) / float(n);
                        float ca[4], cb[4];
                        sample(A, float(x) - s * vx, float(y) - s * vy, ca);
                        sample(B, float(x) + (1.f - s) * vx, float(y) + (1.f - s) * vy, cb);
                        for (int k = 0; k < 4; ++k) acc[k] += ca[k] + (cb[k] - ca[k]) * s;
                    }
                    const float invN = 1.f / float(n);
                    for (int k = 0; k < 4; ++k) acc[k] *= invN;
                }
                for (int k = 0; k < 4; ++k) d[size_t(x) * 4 + k] += acc[k] * float(wgt);
            }
        });
        total += wgt;
    }
};

Exposure::Exposure(double t, float width, int encoding, int frameCount, bool interpolate) : d(new Impl) {
    d->t = t;
    d->width = std::max(width, 0.f);
    d->encoding = encoding;
    d->point = d->width < 1e-3f;
    d->nearestOnly = d->point && !interpolate;
    d->a = t - d->width / 2.0;
    d->b = t + d->width / 2.0;
    // About 128 positions over the whole exposure, 48 in any one gap.
    const int gaps = std::max(1, frameCount - 1);
    d->mostSamples = std::min(48, std::max(1, 128 / gaps));
}

Exposure::~Exposure() = default;

bool Exposure::needsMore() const { return !d->done; }

void Exposure::add(Image&& frame, int time) {
    Impl& m = *d;
    if (m.done || frame.empty()) return;
    if (m.first) {
        m.first = false;
        m.w = frame.w;
        m.h = frame.h;
        if (!m.nearestOnly && m.b <= double(time)) {  // the exposure is over before this frame
            m.early = std::move(frame);
            m.done = true;
            return;
        }
        m.a = std::max(m.a, double(time));
        if (!m.nearestOnly) m.prevPyr = pyramidOf(frame);
        m.prev = std::move(frame);
        m.prevTime = time;
        return;
    }
    if (frame.w != m.w || frame.h != m.h || time <= m.prevTime) return;
    if (m.nearestOnly) {
        if (std::fabs(time - m.t) < std::fabs(m.prevTime - m.t)) {
            m.prev = std::move(frame);
            m.prevTime = time;
        } else {
            m.done = true;  // getting further away
        }
        return;
    }
    const double t0 = m.prevTime, t1 = time;
    double lo = std::max(m.a, t0), hi = std::min(m.b, t1);
    const bool inGap = m.point ? (m.t > t0 && m.t < t1) : (hi - lo > 1e-6);
    Pyramid pyr = pyramidOf(frame);  // from the picture as it is, before linear light
    bool linear = false;
    if (inGap) {
        const Flow flow = estimateFlow(m.prevPyr, pyr);
        if (!m.prevLinear) m.toLinear(m.prev);
        m.toLinear(frame);
        linear = true;
        if (m.point) {
            const float s = float((m.t - t0) / (t1 - t0));
            m.gatherSpan(m.prev, frame, flow, s, s, 1.0);
        } else {
            m.gatherSpan(m.prev, frame, flow, float((lo - t0) / (t1 - t0)), float((hi - t0) / (t1 - t0)), hi - lo);
        }
    }
    if (m.b <= t1) {
        // Nothing after this frame is in the exposure. Keep this frame only if
        // it may be the answer itself (nothing gathered: it is the nearest).
        m.done = true;
        if (m.total > 0) {
            m.prev = Image();
            return;
        }
    }
    m.prev = std::move(frame);
    m.prevTime = time;
    m.prevLinear = linear;
    m.prevPyr = std::move(pyr);
}

bool Exposure::finish(Image& out, bool* linear) {
    Impl& m = *d;
    if (linear) *linear = false;
    if (!m.early.empty()) {
        out = std::move(m.early);
        return true;
    }
    if (m.total > 0 && linear) {
        // Left in linear light for render(), which wants it that way: one
        // trip through the encoding's curve saved in each direction.
        const float inv = float(1.0 / m.total);
        parallelFor(m.h, [&](int y) {
            float* p = m.res.row(y);
            for (int x = 0; x < m.w * 4; ++x) p[x] *= inv;
        });
        out = std::move(m.res);
        *linear = true;
        return true;
    }
    if (m.total > 0) {
        const Curve& cv = curveFor(m.encoding);
        const float inv = float(1.0 / m.total);
        const int enc_ = m.encoding;
        parallelFor(m.h, [&](int y) {
            float* p = m.res.row(y);
            for (int x = 0; x < m.w * 4; x += 4) {
                for (int c = 0; c < 3; ++c) p[x + c] = enc(cv, p[x + c] * inv, enc_);
                p[x + 3] *= inv;
            }
        });
        out = std::move(m.res);
        return true;
    }
    if (m.prev.empty()) return false;
    out = std::move(m.prev);  // one frame, or none of them inside the exposure: the nearest
    return true;
}

void exposeMotion(std::vector<Image>& frames, const std::vector<int>& times, double t, float width,
                  int encoding, Image& out) {
    if (frames.empty()) return;
    Exposure ex(t, width, encoding, int(frames.size()), false);
    for (size_t i = 0; i < frames.size(); ++i) ex.add(std::move(frames[i]), times[i]);
    ex.finish(out);
}

// ------------------------------------------------------------ smear

namespace {
uint32_t smearHash(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t h = x * 0x8DA6B343u ^ y * 0xD8163841u ^ seed * 0xCB1AB31Fu;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}
}  // namespace

bool smearExposure(Image&& frame, const Image* before, const Image* after, double offset, float width,
                   int encoding, Image& out, bool* linear) {
    if (linear) *linear = false;
    if (frame.empty()) return false;
    const bool useBefore = before && before->w == frame.w && before->h == frame.h;
    const bool useAfter = after && after->w == frame.w && after->h == frame.h;
    if (!(width > 0.f) || (!useBefore && !useAfter)) {
        out = std::move(frame);
        return true;
    }
    // How each part of the frame moves: toward the next frame (forward) and
    // toward the one before (back). Where only one is known, the other is its
    // reverse (steady motion).
    const Pyramid pf = pyramidOf(frame);
    Flow fwd, back;
    if (useAfter) fwd = estimateFlow(pf, pyramidOf(*after));
    if (useBefore) back = estimateFlow(pf, pyramidOf(*before));
    const bool haveFwd = useAfter, haveBack = useBefore;

    // The frame in linear light, where exposures add. A value that isn't a
    // number becomes black here, so it can't be smeared into its neighbours.
    const Curve& cv = curveFor(encoding);
    parallelFor(frame.h, [&](int y) {
        float* p = frame.row(y);
        for (int x = 0; x < frame.w * 4; x += 4) {
            for (int c = 0; c < 3; ++c) {
                const float l = dec(cv, p[x + c], encoding);
                p[x + c] = std::isfinite(l) ? l : 0.f;
            }
            if (!std::isfinite(p[x + 3])) p[x + 3] = 0.f;
        }
    });
    const float lo = float(offset - width / 2.0), hi = float(offset + width / 2.0);
    const uint32_t seed = uint32_t(int64_t(std::floor(offset * 64.0 + width * 4096.0)) & 0xFFFFFFFF);
    Image res(frame.w, frame.h);
    parallelFor(frame.h, [&](int y) {
        float* d = res.row(y);
        for (int x = 0; x < frame.w; ++x) {
            // Where this spot of the picture was a frame later, and a frame
            // earlier, in pixels.
            float fx = 0.f, fy = 0.f, bx = 0.f, by = 0.f;
            if (haveFwd) fwd.at(float(x), float(y), fx, fy);
            if (haveBack) back.at(float(x), float(y), bx, by);
            if (!haveFwd) { fx = -bx; fy = -by; }
            if (!haveBack) { bx = -fx; by = -fy; }
            // At time tau (in frames, 0 = this frame) the thing now here was
            // tau of the way along its path. The light that fell on this spot
            // of film came from what passed over it: the picture tau of the
            // way back along that path.
            auto shiftAt = [&](float tau, float& sx, float& sy) {
                if (tau >= 0.f) { sx = tau * fx; sy = tau * fy; }
                else { sx = -tau * bx; sy = -tau * by; }
            };
            float ax, ay, zx, zy;
            shiftAt(lo, ax, ay);
            shiftAt(hi, zx, zy);
            // (How far the path runs, in pixels: through this frame's own
            // position when the exposure spans it.)
            const float span = lo < 0.f && hi > 0.f ? std::fabs(ax) + std::fabs(ay) + std::fabs(zx) + std::fabs(zy)
                                                    : std::fabs(zx - ax) + std::fabs(zy - ay);
            // Positions about a pixel apart along the path, each pixel at its
            // own small offsets within their steps: spaced the same for every
            // pixel, a fast edge comes out stepped; offset, the steps become a
            // fine grain along the streak, as on film.
            const int n = std::min(std::max(int(std::ceil(span)), 1), 96);
            const uint32_t h0 = smearHash(uint32_t(x), uint32_t(y), seed);
            float acc[4] = {0, 0, 0, 0};
            for (int q = 0; q < n; ++q) {
                const float r = n > 1 ? float((h0 ^ (uint32_t(q) * 0x9E3779B9u)) * 0x85EBCA6Bu >> 8) * (1.f / 16777216.f) : 0.5f;
                const float tau = lo + (hi - lo) * (float(q) + r) / float(n);
                float sx, sy, c[4];
                shiftAt(tau, sx, sy);
                sampleRGBA(frame, float(x) - sx, float(y) - sy, c);
                for (int k = 0; k < 4; ++k) acc[k] += c[k];
            }
            const float inv = 1.f / float(n);
            for (int k = 0; k < 4; ++k) d[size_t(x) * 4 + k] = acc[k] * inv;
        }
    });
    if (linear) {
        out = std::move(res);
        *linear = true;
        return true;
    }
    parallelFor(res.h, [&](int y) {
        float* p = res.row(y);
        for (int x = 0; x < res.w * 4; x += 4)
            for (int c = 0; c < 3; ++c) p[x + c] = enc(cv, p[x + c], encoding);
    });
    out = std::move(res);
    return true;
}

// ------------------------------------------------------------ hand crank

namespace {

// u(tau): the swing, between -1 and 1. One regular wave (the rhythm) and four
// slower and faster ones that never line up (the randomness).
const int kCrankWaves = 5;
const double kCrankShare[kCrankWaves - 1] = {0.45, 0.30, 0.15, 0.10};
const double kCrankPeriod[kCrankWaves - 1] = {1.31, 2.13, 0.62, 0.37};  // of the cycle

// The camera's speed is rate(u) = c0 + a u: a straight swing between the
// limits, averaging their middle. (b u^2 is there for a bowed swing; it is
// 0.) Being sums of cosines, it can be added up exactly. With Keep Length
// the fastest is worked out so the average, jolts and all, is normal speed.
struct CrankModel {
    bool on = false;
    double c[kCrankWaves], w[kCrankWaves], ph[kCrankWaves];
    double c0 = 1, a = 0, b = 0, mean = 1;
    double hi = 1;  // the fastest the swing goes, x normal
    // Jolts (see Crank). Times in real frames: each jolt sits in its own slot
    // of `jT` and starts at a random point in it, holds the slow speed for
    // `jH`, eases back over `jR`, then makes the time up over `jK` (a few
    // seconds, in the action's timing only).
    bool jolting = false;
    double jT = 0, jH = 0, jR = 0, jK = 48, jFps = 1;
    double jBias = 0;  // how far ahead the jolts put the action, on average (see setJoltBias)
    double jLoss = 0;  // the time an average jolt loses, in frames
    uint64_t jSeed = 0;
    // (rate - mean) as plain cosines: amp * cos(om * tau + phase)
    int n = 0;
    double amp[kCrankWaves + kCrankWaves * kCrankWaves], om[kCrankWaves + kCrankWaves * kCrankWaves],
        phase[kCrankWaves + kCrankWaves * kCrankWaves];

    double swing(double tau) const {
        double u = 0;
        for (int i = 0; i < kCrankWaves; ++i) u += c[i] * std::cos(w[i] * tau + ph[i]);
        return u;
    }
    double swingRate(double tau) const {
        const double u = swing(tau);
        return c0 + a * u + b * u * u;
    }
    // The camera's speed while the shutter is open: what a frame's brightness
    // and blur follow. The catches are in it; the making up of their lost
    // time is not (see pace()).
    double rate(double tau) const { return std::max(0.02, baseRate(tau) - joltDip(tau)); }
    // How fast the film goes by: what the action's timing follows. The same,
    // plus the evening out of each jolt's loss: the action runs a little
    // fast or slow for a while, the brightness is left alone.
    double pace(double tau) const {
        return std::max(0.02, baseRate(tau) - joltDip(tau) + joltCatchUp(tau));
    }
    // How far ahead of a steady camera the crank has got by tau, in frames.
    // (With True Speed the holds are added from Start Frame: see holdShift.)
    double ahead(double tau) const {
        double e = 0;
        for (int k = 0; k < n; ++k) e += amp[k] / om[k] * std::sin(om[k] * tau + phase[k]);
        return (e + joltAhead(tau) + (keep ? holdAheadKeep(tau) : 0.0)) / mean;
    }
    // The swing's speed added up from 0 to x (exactly: sums of cosines).
    double swingSum(double x) const {
        double e = c0 * x;
        for (int k = 0; k < n; ++k) e += amp[k] / om[k] * std::sin(om[k] * x + phase[k]);
        return e;
    }

    // ---- holds: now and then the hand settles at one speed, under or over
    // normal, for a while, then goes back to swinging. Each hold sits in its
    // own slot of time (hT); its speed is anywhere from Slowest to Fastest
    // (evenly in stops), its length on screen around Hold Length (half to
    // twice). It eases in and out, and keeps a little of the swing's wobble
    // (a hand is never quite steady).
    // With Keep Length the operator then makes up for it: straight after, an
    // answering hold just as long, as far over the swing as the hold was
    // under (or under, if it was over), so the time evens out exactly.
    bool holding = false, keep = false;
    double hT = 240, hLen = 36, lo = 1, mid = 1, normalFps = 24, holdMeanShift = 0;
    uint64_t hSeed = 0;
    struct Part {
        double t0 = 0, len = 0, e = 1, H = 1;
    };
    struct Hold {
        int64_t i = 0;
        int parts = 0;
        Part p[2];
        double total = 0;  // the time it gains (+) or loses, all told
    };
    mutable std::unordered_map<int64_t, Hold> hMemo;
    double holdRandom(int64_t i, uint64_t k) const {
        return double(mix64(mix64(hSeed + uint64_t(i) * 0x9E3779B97F4A7C15ull) + k) >> 11) / 9007199254740992.0;
    }
    static double partW(const Part& q, double u) {
        if (u <= 0 || u >= q.len) return 0;
        const double pi = 3.141592653589793;
        if (u < q.e) return 0.5 * (1.0 - std::cos(pi * u / q.e));
        if (u > q.len - q.e) return 0.5 * (1.0 - std::cos(pi * (q.len - u) / q.e));
        return 1;
    }
    // How much faster (or slower) than the swing a hold makes the camera.
    double partDelta(const Part& q, double tau) const {
        const double w = partW(q, tau - q.t0);
        return w > 0 ? w * ((q.H - mid) - 0.85 * (swingRate(tau) - mid)) : 0.0;
    }
    // The time a part has gained by u into it (in frames; less than 0 when
    // it is slower than the swing would have been). Its middle exactly, its
    // easing in and out by Simpson's rule.
    double partBy(const Part& q, double u) const {
        u = std::min(std::max(u, 0.0), q.len);
        auto simpson = [&](double a, double b) {
            if (b <= a) return 0.0;
            const int k = 12;
            const double st = (b - a) / k;
            double sum = partDelta(q, q.t0 + a) + partDelta(q, q.t0 + b);
            for (int j = 1; j < k; ++j) sum += (j % 2 ? 4.0 : 2.0) * partDelta(q, q.t0 + a + j * st);
            return sum * st / 3.0;
        };
        const double a = q.e, b = q.len - q.e;
        double total = simpson(0.0, std::min(u, a));
        if (u > a) {
            const double x = std::min(u, b), L = x - a;
            total += (q.H - mid) * L - 0.85 * (swingSum(q.t0 + x) - swingSum(q.t0 + a) - mid * L);
        }
        if (u > b) total += simpson(b, u);
        return total;
    }
    const Hold& hold(int64_t i) const {
        auto it = hMemo.find(i);
        if (it != hMemo.end()) return it->second;
        if (hMemo.size() > 100000) hMemo.clear();
        Hold h;
        h.i = i;
        Part& q = h.p[0];
        q.H = hi > lo ? lo * std::pow(hi / lo, holdRandom(i, 3)) : lo;
        const double onScreen = hLen * std::exp2(2.0 * holdRandom(i, 1) - 1.0);
        // On screen the hold is H frames for each frame of the camera's time.
        q.len = std::min(std::max(onScreen / q.H, 4.0), (keep ? 0.45 : 0.9) * hT);
        q.e = std::min(0.25 * q.len, 0.5 * normalFps);
        q.t0 = double(i) * hT + holdRandom(i, 2) * (hT - (keep ? 2.0 : 1.0) * q.len);
        h.parts = 1;
        const double gained = partBy(q, q.len);
        if (keep) {
            // The answer: as long, at the speed that gains back exactly what
            // the hold gained or lost (its time is (H - mid) times its
            // length, less the eased ends: len - e, plus the wobble's).
            Part& r = h.p[1];
            r = q;
            r.t0 = q.t0 + q.len;
            r.H = mid;
            const double atMid = partBy(r, r.len);
            r.H = std::max(0.05, mid + (-gained - atMid) / (r.len - r.e));
            h.parts = 2;
        }
        h.total = 0;
        for (int k = 0; k < h.parts; ++k) h.total += partBy(h.p[k], h.p[k].len);
        return hMemo[i] = h;
    }
    double holdBy(const Hold& h, double tau) const {
        double e = 0;
        for (int k = 0; k < h.parts; ++k) e += partBy(h.p[k], tau - h.p[k].t0);
        return e;
    }
    double holdDelta(double tau) const {
        if (!holding) return 0;
        const Hold& h = hold(int64_t(std::floor(tau / hT)));
        double d = 0;
        for (int k = 0; k < h.parts; ++k) d += partDelta(h.p[k], tau);
        return d;
    }
    double baseRate(double tau) const { return swingRate(tau) + holdDelta(tau); }
    double holdTotal(int64_t i) const { return hold(i).total; }
    // Keep Length: a hold and its answer add up to nothing, so only the one
    // under way counts (and what little the answer couldn't quite even out).
    double holdAheadKeep(double tau) const {
        if (!holding) return 0;
        return holdBy(hold(int64_t(std::floor(tau / hT))), tau);
    }
    // True Speed: the time the holds have gained (or lost) since `from`,
    // for good: nothing makes it up.
    double holdShift(double from, double tau) const {
        if (!holding) return 0;
        const int64_t ks = int64_t(std::floor(from / hT)), kt = int64_t(std::floor(tau / hT));
        double e = holdBy(hold(kt), tau) - holdBy(hold(ks), from);
        for (int64_t i = ks; i < kt; ++i) e += holdTotal(i);
        for (int64_t i = kt; i < ks; ++i) e -= holdTotal(i);
        return e;
    }
    double reach() const {
        double e = 0;
        for (int k = 0; k < n; ++k) e += std::fabs(amp[k] / om[k]);
        // (What one jolt can put the action out by, at most: its loss, the
        // average loss and their difference; times how many can be under way
        // at once: catches never overlap, but a correction runs on under
        // later jolts.)
        if (jolting) e += (std::ceil((jT + jH + jR + jK) / jT) + 2.0) * 3.0 * hi * (jH + jR) + std::fabs(jBias);
        // (Keep Length: a hold can be out by its length times how far its
        // speed is from the swing's, until its answer evens it out.)
        if (holding && keep) e += 0.45 * hT * (hi + mid);
        return e / mean;
    }

    // One jolt: where it starts, the speed it catches down to, and the time
    // it loses. That time stays lost (the action is that much further on, as
    // with a real camera), except for how far it differs from an average
    // jolt's: that is evened out over the next few seconds (A, a little fast
    // or a little slow), so every jolt costs exactly the average and the
    // timing never wanders. During the catch the camera goes from the swing's
    // speed to `target` and back: never stopping or running backwards. Each
    // jolt is a bit shallower or deeper than the last.
    struct Jolt {
        double t0 = 0, target = 1, lost = 0, A = 0, K = 1;
    };
    double joltRandom(int64_t i, uint64_t k) const {
        return double(mix64(mix64(jSeed + uint64_t(i) * 0x9E3779B97F4A7C15ull) + k) >> 11) / 9007199254740992.0;
    }
    double joltStart(int64_t i) const { return double(i) * jT + joltRandom(i, 1) * (jT - (jH + jR)); }
    // The catch's shape: caught quickly (over the first fifth, so the speed
    // never jumps), held, then eased back.
    double g(double u) const {
        if (u <= 0) return 0;
        const double in = 0.2 * jH;
        if (u < in) return 0.5 * (1.0 - std::cos(3.141592653589793 * u / in));
        if (u < jH) return 1;
        if (u < jH + jR) return 0.5 * (1.0 + std::cos(3.141592653589793 * (u - jH) / jR));
        return 0;
    }
    // How much slower than the swing the camera runs, u into the jolt: from
    // the swing's speed down to `target` and back, so it never stops.
    double dip(const Jolt& j, double u) const { return g(u) * std::max(0.0, baseRate(j.t0 + u) - j.target); }
    // The time lost by u (Simpson's rule over the hold and the easing back
    // separately; the same sums for the whole jolt as for its total).
    double lostBy(const Jolt& j, double u) const {
        auto simpson = [&](double a, double b) {
            if (b <= a) return 0.0;
            const int n = 16;
            const double hstep = (b - a) / n;
            double sum = dip(j, a) + dip(j, b);
            for (int k = 1; k < n; ++k) sum += (k % 2 ? 4.0 : 2.0) * dip(j, a + k * hstep);
            return sum * hstep / 3.0;
        };
        u = std::min(std::max(u, 0.0), jH + jR);
        const double in = 0.2 * jH;  // (each piece of the shape summed on its own)
        return simpson(0.0, std::min(u, in)) + (u > in ? simpson(in, std::min(u, jH)) : 0.0) +
               (u > jH ? simpson(jH, u) : 0.0);
    }
    // One jolt: its catch (down to the jolt speed, or a little short of it:
    // between three quarters and all of the way, in stops), and the time it
    // loses. Its difference from the average loss is evened out over the
    // next few seconds (A; see pace()). The loss is measured against the
    // swing alone, so jolts never depend on one another.
    Jolt jolt(int64_t i) const {
        Jolt j;
        j.t0 = joltStart(i);
        j.target = jFps * std::exp2(0.25 * std::log2(1.0 / jFps) * joltRandom(i, 2));
        j.lost = lostBy(j, jH + jR);
        j.K = jK;
        j.A = (j.lost - jLoss) / (0.75 * j.K);
        return j;
    }
    // The catch-up's shape over K: eased in over the first quarter, steady,
    // eased out over the last (h, adding up to 0.75 K), and its running total.
    // Steady rather than a hump: the same time made up at half the peak speed.
    static double h(double v, double K) {
        if (v <= 0 || v >= K) return 0;
        const double e = 0.25 * K;
        if (v < e) return 0.5 * (1.0 - std::cos(3.141592653589793 * v / e));
        if (v > K - e) return 0.5 * (1.0 - std::cos(3.141592653589793 * (K - v) / e));
        return 1;
    }
    static double Hh(double v, double K) {
        const double e = 0.25 * K, pi = 3.141592653589793;
        auto rise = [&](double x) { return 0.5 * x - e / (2.0 * pi) * std::sin(pi * x / e); };  // total of the easing over x
        if (v <= 0) return 0;
        if (v < e) return rise(v);
        if (v < K - e) return rise(e) + (v - e);
        if (v < K) return rise(e) + (K - 2.0 * e) + (rise(e) - rise(K - v));
        return 0.75 * K;
    }
    // Every jolt still under way at tau (its catch, or its catch-up), and
    // how far into it tau is.
    template <class F>
    void eachJolt(double tau, F f) const {
        const int64_t last = int64_t(std::floor(tau / jT)), first = int64_t(std::floor((tau - (jH + jR + jK)) / jT)) - 1;
        for (int64_t i = first; i <= last; ++i) {
            const double u = tau - joltStart(i);
            if (u > 0 && u < jH + jR + jK) f(jolt(i), u);
        }
    }
    double joltDip(double tau) const {
        if (!jolting) return 0;
        double d = 0;
        eachJolt(tau, [&](const Jolt& j, double u) { d += dip(j, u); });
        return d;
    }
    double joltCatchUp(double tau) const {
        if (!jolting) return 0;
        double c = 0;
        eachJolt(tau, [&](const Jolt& j, double u) { c += j.A * h(u - jH - jR, j.K); });
        return c;
    }
    // How far ahead of the camera's average speed the jolts have put the
    // action by tau. Each slot of time is owed an average jolt's loss (spread
    // evenly over the slot); its jolt loses its own, and its correction
    // pays the difference: once all three are done, they cancel.
    double joltAhead(double tau) const {
        if (!jolting) return 0;
        double e = 0;
        const int64_t last = int64_t(std::floor(tau / jT));
        const int64_t first = int64_t(std::floor((tau - (jT + jH + jR + jK)) / jT)) - 1;
        for (int64_t i = first; i <= last; ++i) {
            const double slot = std::min(std::max((tau - double(i) * jT) / jT, 0.0), 1.0);
            double x = jLoss * slot;
            const double u = tau - joltStart(i);
            if (u > 0) {
                const Jolt j = jolt(i);
                x += -lostBy(j, u) + j.A * Hh(u - jH - jR, j.K);
            }
            e += x;
        }
        return e - jBias;
    }
};

// The jolts put the action a little ahead or behind for a while (each slot
// is owed its loss before or after the jolt in it takes it). On average that
// is taken off, so the action stays centred: with Keep Length on the edit,
// with True Speed on the camera's average speed from Start Frame.
// With True Speed the holds change the camera's average speed (slow holds
// last longer in its time than fast ones): what they gain or lose on
// average, per frame. (Only for showing how fast the shot plays; the timing
// itself adds up the real holds from Start Frame.)
void finishHolds(CrankModel& m) {
    if (!m.holding || m.keep) return;
    // (Holds differ a lot, a long slow one gaining a hundred frames, so the
    // average needs many.)
    double sum = 0;
    const int k = 4096;
    for (int i = 0; i < k; ++i) sum += m.holdTotal(i + 1000000);
    m.holdMeanShift = sum / (k * m.hT);
    m.hMemo.clear();
}

void setJoltBias(CrankModel& m) {
    if (!m.jolting) return;
    m.jBias = 0;
    const int slots = 96, per = 12;
    double sum = 0;
    for (int i = 0; i < slots; ++i)
        for (int k = 0; k < per; ++k) sum += m.joltAhead((double(i) + (k + 0.5) / per) * m.jT);
    m.jBias = sum / (slots * per);
}

CrankModel buildCrankModel(const Crank& ck) {
    CrankModel m;
    const double normal = std::max(double(ck.normal), 1.0);
    double lo = std::max(double(ck.slowest), 0.5) / normal, hi = std::max(double(ck.fastest), 0.5) / normal;
    if (ck.keepLength) hi = std::max(lo, 1.0);  // (worked out below)
    if (hi < lo) std::swap(lo, hi);
    const bool jolts = ck.jolts > 0.f;
    if (!ck.on || (std::fabs(lo - 1.0) < 1e-6 && std::fabs(hi - 1.0) < 1e-6 && !jolts)) return m;
    m.on = true;
    if (jolts) {
        m.jolting = true;
        m.jFps = std::min(std::max(double(ck.joltFps), 2.0), normal) / normal;
        m.jT = normal / std::min(double(ck.jolts), std::min(6.0, normal / 2.0));
        // The catch lasts about one frame of film, the recovery about
        // joltRecovery frames. In real time both are longer, by how slowly
        // the film goes by then: the jolt speed (half way back, on average,
        // for the recovery), plus, with Keep Length, the making up of earlier
        // jolts' lost time, which goes on underneath (on average, what a
        // jolt loses per slot).
        const double rec = std::max(double(ck.joltRecovery), 0.25);
        double catchUp = 0;
        for (int it = 0; it < (ck.keepLength ? 8 : 1); ++it) {
            m.jH = 1.0 / (m.jFps + catchUp);
            m.jR = rec / (0.5 * (m.jFps + 1.0) + catchUp);
            catchUp = (1.0 - m.jFps) * (0.9 * m.jH + 0.5 * m.jR) / m.jT;
        }
        // Jolts closer together than they last: each gets at most most of its
        // slot, so two catches never overlap. The recovery is cut first; the
        // catch must still last a frame of film to show, so when there's no
        // room for that the camera can't get as slow: frequent jolts are
        // shallower, as they would be for a real hand.
        const double room = 0.8 * m.jT;
        if (m.jH + m.jR > room) {
            m.jR = std::min(m.jR, 0.4 * room);
            m.jH = room - m.jR;
            m.jFps = std::min(std::max(m.jFps, 1.0 / m.jH), 1.0);
        }
        // A jolt's difference from the average loss is evened out over two
        // seconds, or three slots if the jolts are rarer than that.
        m.jK = std::max(2.0 * normal, 3.0 * m.jT);

        m.jSeed = mix64(uint64_t(ck.seed) ^ 0x4A4F4C54ull);  // ("JOLT": its own pattern, apart from the swing's)
    }
    // What an average jolt loses: the speed it drops by (from the swing's
    // average to the average catch: each goes a random part of the way to
    // the jolt speed), over the catch's shape (a fifth eased in, held, eased
    // back: 0.9 of the catch, half the recovery).
    const double shape = jolts ? 0.9 * m.jH + 0.5 * m.jR : 0.0;
    double avgTarget = 0;
    if (jolts) {
        const double k = 0.25 * std::log2(1.0 / m.jFps);  // a catch's target is jFps * 2^(k r), r in 0..1
        avgTarget = k > 1e-9 ? m.jFps * (std::exp2(k) - 1.0) / (k * std::log(2.0)) : m.jFps;
    }
    double mid = 0.5 * (lo + hi);
    if (ck.keepLength) {
        // Keep Length: the camera runs as far over normal speed at the top of
        // its swing as under at the bottom, so its average is normal. Slowest
        // stays; Fastest follows. The jolts' lost time is made up in the
        // action instead (each jolt's whole loss, over the next few seconds):
        // a catch stalls the camera for a good part of a second, and making
        // that up in the swing would need it to run at three times normal
        // speed, darkening the whole shot.
        mid = 1.0;
        if (lo > mid) lo = mid;  // (a Slowest above normal: no swing)
        hi = 2.0 * mid - lo;
    }
    m.hi = hi;
    m.lo = lo;
    m.mid = mid;
    m.keep = ck.keepLength;
    m.normalFps = normal;
    if (ck.holds > 0.f && hi > lo + 1e-6) {
        // A hold every hT frames of the camera's time on average (at most one
        // every two seconds' worth: a hold needs room to settle).
        m.holding = true;
        m.hT = std::max(60.0 * normal / double(ck.holds), 2.0 * normal);
        m.hLen = std::max(double(ck.holdLength), 2.0);
        m.hSeed = mix64(uint64_t(ck.seed) ^ 0x484F4C44ull);  // ("HOLD")
    }
    // True Speed: a jolt's lost time stays lost; only its difference from
    // the average is evened out. Keep Length: all of it is made up.
    if (jolts && !ck.keepLength) m.jLoss = std::max(0.0, mid - avgTarget) * shape;
    if (std::fabs(hi - lo) < 1e-9) {  // no swing: a steady camera, perhaps with jolts
        for (int i = 0; i < kCrankWaves; ++i) m.c[i] = m.w[i] = m.ph[i] = 0.0;
        m.c0 = mid;
        m.mean = mid - (jolts ? m.jLoss / m.jT : 0.0);
        finishHolds(m);
        setJoltBias(m);
        return m;
    }
    const double twoPi = 6.283185307179586;
    const double R = std::min(std::max(double(ck.randomness), 0.0), 1.0);
    const double cycle = std::max(double(ck.cycle), 2.0);
    m.c[0] = 1.0 - R;
    m.w[0] = twoPi / cycle;
    for (int i = 1; i < kCrankWaves; ++i) {
        m.c[i] = R * kCrankShare[i - 1];
        m.w[i] = twoPi / (cycle * kCrankPeriod[i - 1]);
    }
    for (int i = 0; i < kCrankWaves; ++i)
        m.ph[i] = double(mix64(mix64(ck.seed) + uint64_t(i) * 977u) >> 11) / 9007199254740992.0 * twoPi;
    m.a = 0.5 * (hi - lo);
    m.b = 0;  // (a straight swing: the average is the middle, as a hand gives it)
    m.c0 = mid;
    // The film's average speed: the swing's, less what the jolts lose.
    m.mean = mid - (jolts ? m.jLoss / m.jT : 0.0);
    // rate - mean = a u + b (u^2 - m2), multiplied out into cosines.
    const double tooSlow = twoPi / 3000.0;  // a wave this slow is as good as a constant
    auto term = [&](double amp, double om, double phase) {
        if (std::fabs(amp) < 1e-12) return;
        if (om < 0) {
            om = -om;
            phase = -phase;
        }
        if (om < tooSlow) return;
        m.amp[m.n] = amp;
        m.om[m.n] = om;
        m.phase[m.n] = phase;
        ++m.n;
    };
    for (int i = 0; i < kCrankWaves; ++i) {
        term(m.a * m.c[i], m.w[i], m.ph[i]);
        term(m.b * 0.5 * m.c[i] * m.c[i], 2.0 * m.w[i], 2.0 * m.ph[i]);
        for (int j = i + 1; j < kCrankWaves; ++j) {
            term(m.b * m.c[i] * m.c[j], m.w[i] + m.w[j], m.ph[i] + m.ph[j]);
            term(m.b * m.c[i] * m.c[j], m.w[i] - m.w[j], m.ph[i] - m.ph[j]);
        }
    }
    finishHolds(m);
    setJoltBias(m);
    return m;
}

}  // namespace

bool sameCrank(const Crank& a, const Crank& b) {
    return a.on == b.on && a.slowest == b.slowest && a.fastest == b.fastest && a.normal == b.normal &&
           a.cycle == b.cycle && a.randomness == b.randomness && a.jolts == b.jolts && a.joltFps == b.joltFps &&
           a.joltRecovery == b.joltRecovery && a.seed == b.seed && a.keepLength == b.keepLength &&
           a.holds == b.holds && a.holdLength == b.holdLength;
}
// Working the crank out (jolts especially) takes a few milliseconds, and
// every frame asks about the same one several times: each thread keeps the
// last few it was asked about.
const CrankModel& crankModel(const Crank& c) {
    const int kKeep = 4;
    thread_local Crank key[kKeep];
    thread_local CrankModel model[kKeep];
    thread_local bool have[kKeep] = {};
    thread_local int next = 0;
    for (int i = 0; i < kKeep; ++i)
        if (have[i] && sameCrank(key[i], c)) return model[i];
    const int i = next;
    next = (next + 1) % kKeep;
    model[i] = buildCrankModel(c);
    key[i] = c;
    have[i] = true;
    return model[i];
}

double crankFastestUsed(const Crank& c) {
    const CrankModel& m = crankModel(c);
    return m.on ? m.hi * std::max(double(c.normal), 1.0) : double(c.fastest);
}

double crankRate(const Crank& c, double tau) {
    const CrankModel& m = crankModel(c);
    return m.on ? m.rate(tau) : 1.0;
}

double crankPace(const Crank& c, double tau) {
    const CrankModel& m = crankModel(c);
    return m.on ? m.pace(tau) : 1.0;
}

double crankMean(const Crank& c) {
    const CrankModel& m = crankModel(c);
    return m.on ? m.mean + m.holdMeanShift : 1.0;
}

double crankHoldFps(const Crank& c, double tau) {
    const CrankModel& m = crankModel(c);
    if (!m.on || !m.holding) return 0.0;
    const CrankModel::Hold& h = m.hold(int64_t(std::floor(tau / m.hT)));
    for (int k = 0; k < h.parts; ++k)
        if (CrankModel::partW(h.p[k], tau - h.p[k].t0) > 0.5) return h.p[k].H * m.normalFps;
    return 0.0;
}

double crankReach(const Crank& c) {
    const CrankModel& m = crankModel(c);
    return m.on ? m.reach() : 0.0;
}

double crankTime(const Crank& c, double n) {
    const CrankModel& m = crankModel(c);
    if (!m.on) return n;
    // True speed: the action runs at the camera's average speed from `start`
    // on (and back), not at normal speed. Around that it swings just as with
    // Keep Length, so a swing that balances around normal is no different.
    const bool trueSpeed = !c.keepLength && std::isfinite(c.start);
    if (trueSpeed) n = c.start + (n - c.start) / m.mean;
    if (m.n == 0 && !m.jolting && !m.holding) return n;
    // Frame n is taken when the crank has turned n frames' worth:
    // tau + ahead(tau) = n (with True Speed, plus what the holds have gained
    // since Start Frame). That only ever rises.
    auto turned = [&](double tau) {
        return tau + m.ahead(tau) + (trueSpeed && m.holding ? m.holdShift(c.start, tau) / m.mean : 0.0);
    };
    const double reach = m.reach() + 1e-6;
    double lo = n - reach, hi = n + reach;
    // (The holds can take True Speed further from n than that: widen.)
    for (int it = 0; it < 40 && turned(lo) > n; ++it) lo -= (hi - lo);
    for (int it = 0; it < 40 && turned(hi) < n; ++it) hi += (hi - lo);
    for (int it = 0; it < 60; ++it) {
        const double mid = 0.5 * (lo + hi);
        if (turned(mid) < n) lo = mid;
        else hi = mid;
    }
    return 0.5 * (lo + hi);
}

struct FrameBlend::Impl {
    int encoding = 0;
    Image first;       // the first frame, as it came (the answer if it is the only one)
    float firstWeight = 0;
    Image sum;         // linear light, weighted
    double total = 0;
    int count = 0;

    // Adds `f` (encoded) times `w` into the sum, in linear light.
    void accumulate(const Image& f, float w) {
        if (sum.empty()) sum = Image(f.w, f.h);
        const Curve& cv = curveFor(encoding);
        const int enc_ = encoding;
        parallelFor(f.h, [&](int y) {
            const float* p = f.row(y);
            float* q = sum.row(y);
            for (int x = 0; x < f.w * 4; x += 4) {
                for (int c = 0; c < 3; ++c) {
                    const float l = dec(cv, p[x + c], enc_);
                    if (std::isfinite(l)) q[x + c] += w * l;
                }
                if (std::isfinite(p[x + 3])) q[x + 3] += w * p[x + 3];
            }
        });
        total += w;
    }
};

FrameBlend::FrameBlend(int encoding) : d(new Impl) { d->encoding = encoding; }
FrameBlend::~FrameBlend() = default;

void FrameBlend::add(Image&& frame, float weight) {
    Impl& m = *d;
    if (frame.empty() || !(weight > 0.f)) return;
    if (m.count > 0) {
        const Image& ref = m.first.empty() ? m.sum : m.first;
        if (frame.w != ref.w || frame.h != ref.h) return;
    }
    ++m.count;
    if (m.count == 1) {
        m.first = std::move(frame);
        m.firstWeight = weight;
        return;
    }
    if (!m.first.empty()) {  // a second frame: now it is a blend
        m.accumulate(m.first, m.firstWeight);
        m.first = Image();
    }
    m.accumulate(frame, weight);
}

bool FrameBlend::finish(Image& out, bool* linear) {
    Impl& m = *d;
    if (linear) *linear = false;
    if (m.count == 0) return false;
    if (m.count == 1) {
        out = std::move(m.first);
        return true;
    }
    const float inv = float(1.0 / m.total);
    const Curve& cv = curveFor(m.encoding);
    const int enc_ = m.encoding;
    const bool keepLinear = linear != nullptr;
    parallelFor(m.sum.h, [&](int y) {
        float* p = m.sum.row(y);
        for (int x = 0; x < m.sum.w * 4; x += 4) {
            for (int c = 0; c < 3; ++c) p[x + c] = keepLinear ? p[x + c] * inv : enc(cv, p[x + c] * inv, enc_);
            p[x + 3] *= inv;
        }
    });
    if (linear) *linear = true;
    out = std::move(m.sum);
    return true;
}

void blendFrames(const std::vector<const Image*>& frames, const std::vector<float>& weights,
                 int encoding, Image& out) {
    if (frames.empty()) return;
    const Image& f0 = *frames[0];
    if (frames.size() == 1) {
        if (&out != &f0) out = f0;
        return;
    }
    Image res(f0.w, f0.h);
    parallelFor(f0.h, [&](int y) {
        float* d = res.row(y);
        for (int x = 0; x < f0.w * 4; x += 4) {
            float acc[4] = {0, 0, 0, 0};
            for (size_t i = 0; i < frames.size(); ++i) {
                const float* s = frames[i]->row(y) + x;
                for (int c = 0; c < 3; ++c) acc[c] += weights[i] * decode(s[c], encoding);
                acc[3] += weights[i] * s[3];
            }
            for (int c = 0; c < 3; ++c) d[x + c] = encode(acc[c], encoding);
            d[x + 3] = acc[3];
        }
    });
    out = std::move(res);
}

}  // namespace flash
