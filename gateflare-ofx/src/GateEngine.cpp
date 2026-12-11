#include "GateEngine.h"

#include <mutex>
#include <exception>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>

#include "Encodings.h"

namespace gate {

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

inline float smoothstep(float a, float b, float x) {
    if (b <= a) return x >= a ? 1.f : 0.f;
    float t = std::min(std::max((x - a) / (b - a), 0.f), 1.f);
    return t * t * (3.f - 2.f * t);
}

// Gaussian-ish blur of an RGB profile (3 box passes), clamped at the ends.
std::vector<float> blurProfile(const std::vector<float>& p, int n, float radius) {
    std::vector<float> a = p, b(p.size());
    const int r = std::max(0, int(std::lround(radius / 1.7f)));
    if (r == 0) return a;
    for (int pass = 0; pass < 3; ++pass) {
        for (int c = 0; c < 3; ++c) {
            float acc = 0;
            for (int i = -r; i <= r; ++i) acc += a[size_t(std::min(std::max(i, 0), n - 1)) * 3 + c];
            for (int x = 0; x < n; ++x) {
                b[size_t(x) * 3 + c] = acc / float(2 * r + 1);
                acc += a[size_t(std::min(x + r + 1, n - 1)) * 3 + c] - a[size_t(std::max(x - r, 0)) * 3 + c];
            }
        }
        std::swap(a, b);
    }
    return a;
}

// Rows of RGBA float pixels that belong to someone else (an Image, or a
// host's image), read in place rather than copied.
struct Rows {
    const char* first = nullptr;
    std::ptrdiff_t step = 0;  // bytes from one row to the next (may be negative)
    const float* row(int y) const { return reinterpret_cast<const float*>(first + std::ptrdiff_t(y) * step); }
};

// The part of the frame the lights are looked for in. Only lights in a strip
// along each flaring edge can flare (and what tells a light from a lit wall
// is only what is close around it), so the middle of the frame, a rectangle,
// is left out: at the default settings that is most of the picture.
struct Ring {
    int w = 0, h = 0;
    int x0 = 0, x1 = 0, y0 = 0, y1 = 0;  // left out: columns x0..x1-1 of rows y0..y1-1 (rows top-down)
    // The strips meet: nothing is left out.
    bool whole() const { return x0 >= x1 || y0 >= y1; }
    bool nothing() const { return x0 <= 0 && x1 >= w && y0 <= 0 && y1 >= h; }
    // fn(xa, xb) for each run of pixels of row y that is in the ring.
    template <class F>
    void runs(int y, F&& fn) const {
        if (whole() || y < y0 || y >= y1) {
            fn(0, w);
        } else {
            if (x0 > 0) fn(0, x0);
            if (x1 < w) fn(x1, w);
        }
    }
};

// The ring that reaches depth[] pixels in from the top, bottom, left and right.
Ring ringOf(int w, int h, const long long depth[4]) {
    Ring r;
    r.w = w;
    r.h = h;
    r.y0 = int(std::min<long long>(depth[0], h));
    r.y1 = h - int(std::min<long long>(depth[1], h));
    r.x0 = int(std::min<long long>(depth[2], w));
    r.x1 = w - int(std::min<long long>(depth[3], w));
    return r;
}

// Running min (or max) over a (2r+1) window along one line of n values.
// Monotonic deque, O(1) per value. dq (n + 1 long) and out (n) are scratch.
template <bool kMax>
void slideLine(float* a, int n, int r, int* dq, float* out) {
    auto better = [](float x, float y) { return kMax ? x >= y : x <= y; };
    int head = 0, tail = 0, next = 0;
    for (int i = 0; i < n; ++i) {
        const int hi = std::min(n - 1, i + r);
        for (; next <= hi; ++next) {
            while (tail > head && better(a[next], a[dq[tail - 1]])) --tail;
            dq[tail++] = next;
        }
        while (dq[head] < i - r) ++head;
        out[i] = a[dq[head]];
    }
    std::copy(out, out + n, a);
}

// Running min (or max) over a square (2r+1) window, along rows, then columns,
// for the pixels of p (w x h) in the ring. Next to the part the ring leaves
// out the windows are cut short there, so within r pixels of it the result
// isn't the true one: callers allow for that.
void slidingExtreme(float* p, const Ring& ring, int r, bool takeMax) {
    struct Block { int xa, xb, ya, yb; };
    const int w = ring.w, h = ring.h;
    // The ring as rectangles of whole lines, cut into pieces to share out:
    // lines along x in `across`, lines along y in `down`.
    std::vector<Block> across, down;
    auto add = [](std::vector<Block>& to, Block b, bool splitRows, int step) {
        if (b.xa >= b.xb || b.ya >= b.yb) return;
        for (int i = splitRows ? b.ya : b.xa, end = splitRows ? b.yb : b.xb; i < end; i += step) {
            Block piece = b;
            (splitRows ? piece.ya : piece.xa) = i;
            (splitRows ? piece.yb : piece.xb) = std::min(i + step, end);
            to.push_back(piece);
        }
    };
    if (ring.whole()) {
        add(across, {0, w, 0, h}, true, 16);
        add(down, {0, w, 0, h}, false, 32);
    } else {
        add(across, {0, w, 0, ring.y0}, true, 16);
        add(across, {0, w, ring.y1, h}, true, 16);
        add(across, {0, ring.x0, ring.y0, ring.y1}, true, 16);
        add(across, {ring.x1, w, ring.y0, ring.y1}, true, 16);
        add(down, {0, ring.x0, 0, h}, false, 32);
        add(down, {ring.x1, w, 0, h}, false, 32);
        add(down, {ring.x0, ring.x1, 0, ring.y0}, false, 32);
        add(down, {ring.x0, ring.x1, ring.y1, h}, false, 32);
    }
    auto slide = [&](float* a, int n, int* dq, float* out) {
        if (takeMax) slideLine<true>(a, n, r, dq, out);
        else slideLine<false>(a, n, r, dq, out);
    };
    parallelFor(int(across.size()), [&](int i) {
        const Block b = across[size_t(i)];
        const int n = b.xb - b.xa;
        std::vector<int> dq(size_t(n) + 1);
        std::vector<float> out(n);
        for (int y = b.ya; y < b.yb; ++y) slide(p + size_t(y) * w + b.xa, n, dq.data(), out.data());
    });
    // Going down a column in place touches a new cache line (and page) at every
    // step, which is slow on a big frame. So a few columns at a time are
    // gathered into lines of their own, filtered, and put back.
    parallelFor(int(down.size()), [&](int i) {
        const Block b = down[size_t(i)];
        const int n = b.yb - b.ya, cols = b.xb - b.xa;
        std::vector<int> dq(size_t(n) + 1);
        std::vector<float> out(n), lines(size_t(cols) * n);
        for (int y = 0; y < n; ++y) {
            const float* row = p + size_t(b.ya + y) * w + b.xa;
            for (int c = 0; c < cols; ++c) lines[size_t(c) * n + y] = row[c];
        }
        for (int c = 0; c < cols; ++c) slide(&lines[size_t(c) * n], n, dq.data(), out.data());
        for (int y = 0; y < n; ++y) {
            float* row = p + size_t(b.ya + y) * w + b.xa;
            for (int c = 0; c < cols; ++c) row[c] = lines[size_t(c) * n + y];
        }
    });
}


inline uint32_t hash3(int32_t x, int32_t y, uint32_t seed) {
    uint32_t h = uint32_t(x) * 0x8da6b343u ^ uint32_t(y) * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return h;
}

// Smooth 2D value noise in [0, 1].
float valueNoise2(float x, float y, uint32_t seed) {
    const float fx = std::floor(x), fy = std::floor(y);
    const int32_t ix = int32_t(fx), iy = int32_t(fy);
    float tx = x - fx, ty = y - fy;
    tx = tx * tx * (3.f - 2.f * tx);
    ty = ty * ty * (3.f - 2.f * ty);
    auto r = [&](int32_t a, int32_t b) { return float(hash3(a, b, seed) >> 8) / 16777216.f; };
    const float a = r(ix, iy), b = r(ix + 1, iy), c = r(ix, iy + 1), d = r(ix + 1, iy + 1);
    const float top = a + (b - a) * tx, bot = c + (d - c) * tx;
    return top + (bot - top) * ty;
}

enum Edge { kTop, kBottom, kLeft, kRight };

// ------------------------------------------------------------ one edge's flare

// Single-channel blur (3 box passes), clamped at the ends.
std::vector<float> blur1(const std::vector<float>& p, int n, float radius) {
    std::vector<float> a = p, b(p.size());
    const int r = std::max(0, int(std::lround(radius / 1.7f)));
    if (r == 0) return a;
    for (int pass = 0; pass < 3; ++pass) {
        float acc = 0;
        for (int i = -r; i <= r; ++i) acc += a[size_t(std::min(std::max(i, 0), n - 1))];
        for (int x = 0; x < n; ++x) {
            b[size_t(x)] = acc / float(2 * r + 1);
            acc += a[size_t(std::min(x + r + 1, n - 1))] - a[size_t(std::max(x - r, 0))];
        }
        std::swap(a, b);
    }
    return a;
}

// Per-channel blur radii (for colour fringing).
std::vector<float> blurChannels(const std::vector<float>& p, int n, const float r[3]) {
    std::vector<float> out(p.size()), one(n);
    for (int c = 0; c < 3; ++c) {
        for (int u = 0; u < n; ++u) one[size_t(u)] = p[size_t(u) * 3 + c];
        const std::vector<float> b = blur1(one, n, r[c]);
        for (int u = 0; u < n; ++u) out[size_t(u) * 3 + c] = b[size_t(u)];
    }
    return out;
}

// Running max over a (2r+1) window (simple, n is a frame side).
void slidingMax1(std::vector<float>& a, int n, int r) {
    std::vector<float> o(a.size());
    for (int i = 0; i < n; ++i) {
        float m = -1e30f;
        for (int j = std::max(0, i - r); j <= std::min(n - 1, i + r); ++j) m = std::max(m, a[size_t(j)]);
        o[size_t(i)] = m;
    }
    a.swap(o);
}

struct FlareGeom {
    int e = 0, n = 0, span = 0, inward = 1, w = 0, h = 0;
    float edgePos = 0, unit = 1;
    // Where the lights are read from: the picture as it came in, and, for
    // each pixel (rows top-down), how much it counts as a source and whether
    // it glows. Only the strip beside the edge is ever filled in.
    Rows in;
    int encoding = 0, upSign = 1;
    const float* weight = nullptr;
    const float* glowMask = nullptr;  // anything glowing (lights and their bloom), 0..1
};

// Which rows (columns, on the sides) beside its edge a flare reads its lights
// from, as distances from the gate edge: + into the frame, - beyond it.
struct Band {
    float reachPx, startPx, rampPx;
    int v0, v1;  // where the lights are summed
    int vin;     // Wait for Exit looks for glow from v0 to here
};

Band bandOf(const Look& L, float unit) {
    Band b;
    b.reachPx = std::max(1.f, L.reach * unit);
    b.startPx = L.flareStart * unit;          // + inside the frame, - beyond the edge
    b.rampPx = std::max(1.f, L.onset * unit);  // how gradually it comes in once it starts
    b.v0 = std::min(-int(std::ceil(b.reachPx * 1.5f)), int(std::floor(b.startPx - b.rampPx)) - 1);
    b.v1 = std::max(0, int(std::ceil(b.startPx)) + 1);
    b.vin = std::max(2, int(std::ceil(3.f * unit)));
    return b;
}

// The row (or column) that is v from the gate edge.
inline int bandRow(const FlareGeom& g, int v) { return int(std::floor(g.edgePos + float(v * g.inward))); }

// How far in from the frame's own border, on the edge's side, the row that is
// vIn from the gate edge lies (counting that row itself).
long long bandDepth(const FlareGeom& g, int vIn) {
    const long long q = bandRow(g, vIn);
    return std::min<long long>(std::max<long long>(g.inward > 0 ? q + 1 : g.span - q, 0), g.span);
}

// True for ordinary numbers. A flare with no light adds exactly nothing as
// long as its settings are ordinary; with wild ones (not a number, or a
// negative Fan, which a host never sends) it can come out as not-a-number.
bool ordinary(const Look& L, float time) {
    const float f[] = {L.intensity, L.flareStart, L.reach, L.onset, L.waitExit, L.depth, L.spread, L.fan,
                       L.edgeGlow, L.bladeAngle, L.bladeSoftness, L.streaks, L.streakDetail, L.shimmer,
                       L.shimmerSpeed, L.core, L.fringe, L.tint[0], L.tint[1], L.tint[2], L.sourceColour,
                       L.saturation, L.farTint[0], L.farTint[1], L.farTint[2], L.exitTint[0], L.exitTint[1],
                       L.exitTint[2], L.pinch, L.lean, L.aim, L.evolve, L.hueDrift, L.falloff, L.veil,
                       L.iridescence, L.rainbowBands, L.rainbowAlong, L.prismEdges, time};
    for (float x : f)
        if (!(std::fabs(x) <= 1e9f)) return false;
    return L.fan >= 0.f;
}

const int K = 6;  // depth levels (the flare widens and softens with depth)

struct Flare {
    Look L;
    float weight = 1.f;
    int n = 0;
    float depthPx = 1, spreadPx = 0, maxD = 1, bladeTan = 0, bladeHw0 = 1, glowFall = 1, flicker = 1;
    float chanScale[3] = {1, 1, 1};
    std::vector<std::vector<float>> levels;   // RGB profile per depth level (plume / beam)
    std::vector<std::vector<float>> den, num; // luminance and luminance*position, per level: where the light is
    std::vector<std::vector<float>> streak;   // streak texture per level
    std::vector<float> glow;                  // RGB
    std::vector<float> cum;                   // RGB prefix sums (blade)
    // Pinch: each light collapsed to where it is and how much light it has.
    struct Src { float cen; float e[3]; float exit; float lean, len, wid; };
    std::vector<Src> srcs;
    float pinchPx = 0, leanTan = 0, neckHw = 1, farFall = 1, halfPerp = 1, meanExit = 0;
    std::vector<float> rays;                  // ray texture across the fan, rho in [-2, 2]
    std::vector<float> veil;                  // RGB, the edge profile blurred very wide
    std::vector<float> exitProf;              // how far out of frame the light feeding each point is (0..1)
    float veilFall = 1, frameH = 100, time = 0;
    unsigned seed = 1;
    static constexpr int kRays = 512;

    static float at1(const std::vector<float>& a, float q, int n) {
        q = std::min(std::max(q, 0.f), float(n - 1));
        const int q0 = std::min(int(q), n - 2 < 0 ? 0 : n - 2);
        const float t = std::min(q - q0, 1.f);
        return n > 1 ? a[size_t(q0)] + (a[size_t(q0 + 1)] - a[size_t(q0)]) * t : a[0];
    }

    // Everything about a point that depends only on how far into the frame it
    // is (v), not on where along the edge. That is the same for a whole row of
    // the picture (top and bottom flares) or a whole column (left and right),
    // and most of the slow maths (the exponentials) is in it, so it is worked
    // out once per row or column, in prepare(), instead of once per pixel.
    struct Depth {
        bool lit = false;  // false: too far in, the flare doesn't reach
        int k0 = 0;
        float v = 0, t = 0, glowK = 0, fall = 0, veilK = 0, far = 0, bladeHw = 1, bladeDim = 1;
    };
    std::vector<Depth> depth;
    // Pinch: the same for each light's cone (one per light per row or column).
    struct Cone {
        bool lit = false;
        float fall = 0, hw = 1, cross = 0, c0 = 0;
    };
    std::vector<Cone> cones;
    bool dark = false;  // no light at this edge: adds nothing
    // Hue Drift's turn for the exit amount most pixels have (everywhere but
    // inside a pinch's cones), so its sine and cosine aren't redone per pixel.
    float hueExit = 0, hueCos = 1, hueSin = 0;
    static void hueTurn(float exitF, float drift, float& c, float& s) {
        const float th = drift * (exitF - 0.5f) * 3.14159265f / 180.f;
        c = std::cos(th);
        s = std::sin(th);
    }

    // vAt(i): how far into the frame row or column i is.
    template <class F>
    void prepare(int count, F&& vAt) {
        depth.assign(size_t(count), Depth());
        if (L.shape == kPinch) cones.assign(size_t(count) * srcs.size(), Cone());
        const float core = std::min(std::max(L.core, 0.f), 1.f);
        const float fo = std::min(std::max(L.falloff, 0.f), 1.f);
        hueExit = L.shape == kPinch ? meanExit : 0.f;
        hueTurn(hueExit, L.hueDrift, hueCos, hueSin);
        for (int i = 0; i < count; ++i) {
            Depth& d = depth[size_t(i)];
            const float v = std::max(vAt(i), 0.f);
            if (v > maxD) continue;
            d.lit = true;
            d.v = v;
            const float fade = 1.f - smoothstep(0.6f * maxD, maxD, v);
            d.glowK = std::exp(-v / glowFall) * L.edgeGlow;
            // A hot, tight core at the edge plus a long subtle tail.
            // (A pinch's hot core is at its focus.)
            const float vc = L.shape == kPinch ? std::fabs(v - pinchPx) : v;
            // Falloff 0: exponential; 1: holds, then drops away (exp of (v/depth)^4).
            const float vd = v / depthPx;
            const float body = L.falloff > 0.f ? std::exp(-std::pow(vd, 1.f + 3.f * std::min(L.falloff, 1.f))) : std::exp(-vd);
            d.fall = ((1.f - core) * body + core * 2.2f * std::exp(-vc / (0.2f * depthPx))) *
                     L.intensity * fade * flicker;
            const float fk = v / maxD * (K - 1);
            d.k0 = std::min(int(fk), K - 2);
            d.t = fk - d.k0;
            if (L.shape == kBlade) {
                d.bladeHw = bladeHw0 + L.fan * 0.5f * v;
                d.bladeDim = std::sqrt(bladeHw0 / d.bladeHw);
            }
            if (!veil.empty()) d.veilK = L.veil * std::exp(-v / veilFall) * fade * flicker * L.intensity;
            d.far = 1.f - std::exp(-v / farFall);
            if (L.shape != kPinch) continue;
            // This far in, each light's flare: its length and width over its
            // life, and where its cone is.
            const float amp = L.intensity * fade * flicker;
            const float dv = v - pinchPx;
            for (size_t k = 0; k < srcs.size(); ++k) {
                const Src& sr = srcs[k];
                Cone& cn = cones[size_t(i) * srcs.size() + k];
                const float dPx = depthPx * sr.len;
                const float vds = v / dPx;
                const float bodys = fo > 0.f ? std::exp(-std::pow(vds, 1.f + 3.f * fo)) : std::exp(-vds);
                cn.fall = ((1.f - core) * bodys + core * 2.2f * std::exp(-std::fabs(dv) / (0.2f * dPx))) * amp;
                if (cn.fall < 1e-6f) continue;
                cn.lit = true;
                const float nh = neckHw * sr.wid;
                const float slope = std::max(0.5f * L.fan * sr.wid, 0.01f);
                const float z0 = nh / slope;  // how far either side of the focus it stays tight
                cn.hw = std::sqrt(nh * nh + slope * slope * dv * dv);
                cn.cross = dv / std::sqrt(dv * dv + z0 * z0);  // -1 before the focus, +1 after
                cn.c0 = sr.cen - sr.lean * dv;
            }
        }
    }

    // The flare's light at u along the edge, in row or column `at` (see prepare()).
    void eval(int u, int at, float* add) const {
        const Depth& d = depth[size_t(at)];
        if (!d.lit) return;
        const float v = d.v, fall = d.fall, t = d.t;
        const int k0 = d.k0;
        float rgb[3] = {0, 0, 0};
        for (int c = 0; c < 3; ++c) rgb[c] += glow[size_t(u) * 3 + c] * d.glowK;

        // Streaks radiate from the light: find where the light is (the
        // centroid of what feeds this point) and squeeze the texture toward it
        // as the flare widens, so the streaks fan out like rays.
        float mod = 1.f;
        float streakVal = 0.5f;
        // (outside a pinch's cone, e.g. in its veil: the lights' average)
        float exitF = L.shape == kPinch ? meanExit : exitProf.empty() ? 0.f : exitProf[size_t(u)];
        // Where across the flare this point is (for the rainbow bands).
        float rayCoord = float(u) / std::max(spreadPx, 2.f);
        if (!streak.empty()) {
            const float uu = L.shape == kBlade ? u - v * bladeTan : float(u);
            float xi = uu;
            const float fan = L.shape == kBeam ? 0.f : L.fan;
            if (fan > 0.f && !den.empty()) {
                const float d0 = at1(den[k0], uu, n), d1 = at1(den[k0 + 1], uu, n);
                const float m0 = at1(num[k0], uu, n), m1 = at1(num[k0 + 1], uu, n);
                const float dd = d0 + (d1 - d0) * t, mm = m0 + (m1 - m0) * t;
                if (dd > 1e-6f) {
                    const float cen = mm / dd;
                    const float sp = std::max(spreadPx, 1.f);
                    xi = cen + (uu - cen) * sp / (sp + fan * v);
                    rayCoord = (uu - cen) / (sp + fan * v);
                }
            }
            const float a = at1(streak[k0], xi, n), b = at1(streak[k0 + 1], xi, n);
            streakVal = a + (b - a) * t;
            mod = std::max(0.f, 1.f + 2.f * L.streaks * (streakVal - 0.5f));
        }

        if (L.shape == kPinch) {
            evalPinch(u, v, at, rgb, rayCoord, streakVal, exitF);
        } else if (L.shape == kPlume || L.shape == kBeam) {
            const float* a = &levels[k0][size_t(u) * 3];
            const float* b = &levels[k0 + 1][size_t(u) * 3];
            for (int c = 0; c < 3; ++c) rgb[c] += (a[c] + (b[c] - a[c]) * t) * fall * mod;
        } else {
            // Blade: a box along the edge, widening with Fan and leaning with
            // Angle: uniform inside, crisp (Blade Softness) at the sides.
            const float hw = d.bladeHw;
            const float centre = u - v * bladeTan;
            auto cumAt = [&](float q, int c) {
                q = std::min(std::max(q, 0.f), float(n));
                const int q0 = std::min(int(q), n - 1);
                const float tq = q - q0;
                const float a0 = cum[size_t(q0) * 3 + c], a1 = cum[size_t(q0 + 1) * 3 + c];
                return a0 + (a1 - a0) * tq;
            };
            rayCoord = (u - v * bladeTan) / hw;
            const float amp = fall * mod / (2.f * bladeHw0) * d.bladeDim;
            for (int c = 0; c < 3; ++c) {
                const float hwc = hw * chanScale[c];  // fringe: red's box a little wider
                rgb[c] += (cumAt(centre + hwc + 0.5f, c) - cumAt(centre - hwc + 0.5f, c)) * amp / chanScale[c];
            }
        }
        // The lights' colour, or white.
        float col[3];
        const float lum = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
        for (int c = 0; c < 3; ++c) col[c] = lum + (rgb[c] - lum) * L.sourceColour;
        // Iridescence: rainbow bands (same brightness, shifted hue), across
        // the depth like thin-film arcs, or along the rays like prism edges,
        // broken up by the streaks.
        if (L.iridescence > 0.f) {
            const float al = std::min(std::max(L.rainbowAlong, 0.f), 1.f);
            const float pe = std::min(std::max(L.prismEdges, 0.f), 1.f);
            const float ph = L.rainbowBands * (al * (0.5f * rayCoord + (0.15f + 1.2f * pe) * streakVal) +
                                               (1.f - al) * (v / std::max(depthPx, 1.f) + 0.35f * streakVal));
            float sp[3];
            for (int c = 0; c < 3; ++c) sp[c] = 0.5f + 0.5f * std::cos(6.2831853f * (ph + c / 3.f));
            const float ls = std::max(0.2126f * sp[0] + 0.7152f * sp[1] + 0.0722f * sp[2], 0.15f);
            // Along the rays, the colour sits on the rays' edges (a narrow band
            // of the streak texture), like a prism's thin spectral lines.
            const float edge = 1.f - smoothstep(0.05f, 0.16f, std::fabs(streakVal - 0.55f));
            // Running along the flare, the hot middle stays white; the colours sit outside it.
            const float mid = al * (1.f - pe) * 0.8f * (1.f - smoothstep(0.1f, 0.55f, std::fabs(rayCoord)));
            const float ir = 0.5f * std::min(std::max(L.iridescence, 0.f), 1.f) * (1.f - pe + pe * edge) * (1.f - mid);
            for (int c = 0; c < 3; ++c) col[c] += (lum * sp[c] / ls - col[c]) * ir;
        }
        // Veil: a wide, low haze (veiling glare), without the streaks.
        if (!veil.empty()) {
            const float vk = d.veilK;
            const float* vv = &veil[size_t(u) * 3];
            const float vl = 0.2126f * vv[0] + 0.7152f * vv[1] + 0.0722f * vv[2];
            for (int c = 0; c < 3; ++c) col[c] += (vl + (vv[c] - vl) * L.sourceColour) * vk;
        }
        // Tint; Far Tint: the colour drifts as the flare goes into the frame; Exit
        // Tint: and as the light goes further out of frame (the flare discolours
        // as it dies).
        const float m = d.far;
        const float xf = smoothstep(0.f, 1.f, exitF);
        float out[3];
        for (int c = 0; c < 3; ++c)
            out[c] = col[c] * L.tint[c] * (1.f + (L.farTint[c] - 1.f) * m) * (1.f + (L.exitTint[c] - 1.f) * xf);
        // Hue Drift: the colour turns over the flare's life (as its light goes out).
        if (L.hueDrift != 0.f) {
            float cA = hueCos, sA = hueSin;
            if (exitF != hueExit) hueTurn(exitF, L.hueDrift, cA, sA);
            const float k = (1.f - cA) / 3.f, r3 = 0.57735027f * sA;
            const float e0 = out[0], e1 = out[1], e2 = out[2];
            out[0] = std::max(0.f, (cA + k) * e0 + (k - r3) * e1 + (k + r3) * e2);
            out[1] = std::max(0.f, (k + r3) * e0 + (cA + k) * e1 + (k - r3) * e2);
            out[2] = std::max(0.f, (k - r3) * e0 + (k + r3) * e1 + (cA + k) * e2);
        }
        // Saturation.
        if (L.saturation != 1.f) {
            const float lo = 0.2126f * out[0] + 0.7152f * out[1] + 0.0722f * out[2];
            for (int c = 0; c < 3; ++c) out[c] = std::max(0.f, lo + (out[c] - lo) * std::max(L.saturation, 0.f));
        }
        for (int c = 0; c < 3; ++c) add[c] += weight * out[c];
    }

    // Pinch: a real focus. Each light's rays come in from the edge, converge
    // to a focal point Pinch % into the frame, cross there and diverge again
    // (Fan sets the angle, the same either side; Spread how tight the focus
    // is). The width follows a smooth hourglass, so the focus is soft. The
    // light's energy is conserved, so the focus is hot and the cone dims as
    // it opens. The rays break up along their length, carry fine filaments
    // and have ragged edges, and blur together at the focus, where they all
    // cross.
    void evalPinch(int u, float v, int at, float* rgb, float& rayCoord, float& streakVal, float& exitF) const {
        if (srcs.empty()) return;
        float wsum = 0.f, rsum = 0.f, ssum = 0.f, xsum = 0.f;
        const float sh = std::min(std::max(L.shimmer, 0.f), 1.f);
        const float tSh = time * L.shimmerSpeed * 0.3f * sh;
        const float lobes = 3.f + 30.f * std::min(std::max(L.streakDetail, 0.f), 1.f);
        const float alongScale = std::max(1.f, 0.15f * depthPx);
        const Cone* cone = &cones[size_t(at) * srcs.size()];
        for (size_t k = 0; k < srcs.size(); ++k) {
            // This light's cone, this far in (see prepare()).
            if (!cone[k].lit) continue;
            const Src& sr = srcs[k];
            const float fall = cone[k].fall, hw = cone[k].hw, cross = cone[k].cross;
            const float rho = (float(u) - cone[k].c0) / hw;
            if (!(std::fabs(rho) <= 2.2f)) continue;  // (also when rho is not a number)
            const float rr = rho * cross;  // which ray (rays swap sides through the focus)
            float tv = 0.5f;
            if (!rays.empty()) {
                const float q = std::min(std::max((rr + 2.f) * 0.25f * (kRays - 1), 0.f), float(kRays - 1));
                // Big rays, broken up along their length, plus fine filaments.
                const float big = at1(rays, q, kRays);
                // (the filaments re-form as they shimmer, rather than just sliding)
                const float brk =
                    valueNoise2(rr * lobes * 0.5f + 50.f + 1.7f * tSh, v / (2.f * alongScale) - tSh, seed + 77u);
                // long, fine filaments along the rays
                const float fine =
                    valueNoise2(rr * lobes * 4.f + 9.f - 2.3f * tSh, v / (8.f * alongScale) - tSh, seed + 78u);
                tv = 0.6f * big + 0.4f * brk + 0.25f * (fine - 0.5f);
            }
            const float mod = std::max(0.f, 1.f + 2.f * L.streaks * std::fabs(cross) * (tv - 0.5f));
            // Ragged edges.
            const float rag = 1.f + 0.35f * (valueNoise2(v / (0.6f * alongScale), rho > 0.f ? 3.f : 11.f,
                                                         seed + 79u) - 0.5f);
            float wl = 0.f;
            for (int c = 0; c < 3; ++c) {
                const float rc = std::fabs(rho) / (chanScale[c] * rag);
                const float k = std::exp(-2.5f * rc * rc) / (1.12f * hw * chanScale[c]);
                const float add = sr.e[c] * k * fall * mod;
                rgb[c] += add;
                wl += add;
            }
            wsum += wl;
            rsum += wl * rr;
            ssum += wl * tv;
            xsum += wl * sr.exit;
        }
        if (wsum > 0.f) {
            rayCoord = rsum / wsum;
            streakVal = ssum / wsum;
            exitF = xsum / wsum;
        }
    }
};

Flare buildFlare(const Look& L, float weight, const FlareGeom& g, float time, unsigned seed) {
    Flare fl;
    fl.L = L;
    fl.weight = weight;
    fl.n = g.n;
    const int n = g.n;
    const float unit = g.unit;
    const Band band = bandOf(L, unit);
    const float reachPx = band.reachPx, startPx = band.startPx, rampPx = band.rampPx;
    fl.depthPx = std::max(1.f, L.depth * unit);
    fl.spreadPx = std::max(0.f, L.spread * unit);
    fl.maxD = fl.depthPx * 5.f;  // exp(-5) < 1%, then faded to zero: never a visible end line
    fl.bladeTan = std::tan(std::min(std::max(L.bladeAngle, -75.f), 75.f) * 3.14159265f / 180.f);
    fl.bladeHw0 = std::max(1.f, fl.spreadPx * 0.5f);
    fl.glowFall = 0.004f * g.h + 1.f;
    const float fr = std::min(std::max(L.fringe, 0.f), 2.f);
    fl.chanScale[0] = 1.f + 0.5f * fr;
    fl.chanScale[2] = std::max(0.2f, 1.f - 0.3f * fr);
    const float sh = std::min(std::max(L.shimmer, 0.f), 1.f);
    fl.flicker = 1.f + 0.25f * sh * (2.f * valueNoise2(time * L.shimmerSpeed * 0.5f, float(g.e), seed + 99u) - 1.f);

    // The light along this edge: from Flare Start (ramping up) out to Reach beyond.
    std::vector<float> prof(size_t(n) * 3, 0.f), exitRaw(size_t(n), 0.f), edgePhase(size_t(n), 0.f);
    const int v0 = band.v0, v1 = band.v1;
    const bool horiz = g.e == kTop || g.e == kBottom;
    const bool wait = L.waitExit > 0.f;
    // With Wait for Exit the build-up (Onset) is measured from when the light's
    // glow clears the edge, so each pixel just switches in at Flare Start.
    const float pixRamp = wait ? std::max(1.f, 0.5f * unit) : rampPx;
    // How much picture there is beyond this edge, and the last stretch of it:
    // a light about to leave the picture is at the end of its flare's life.
    const float marginPx = g.inward > 0 ? g.edgePos : float(g.span) - g.edgePos;
    const float tailPx = std::max(1.f, std::min(0.5f * marginPx, 6.f * unit));

    // Wait for Exit: each light's clearance, how far the innermost part of its
    // glow is beyond the edge (<= 0 while it still shows inside the frame).
    std::vector<float> clear;
    if (wait) {
        clear.assign(size_t(n), 1e9f);
        const int vin = band.vin;
        for (int u = 0; u < n; ++u) {
            for (int v = vin; v >= v0; --v) {
                const int q = bandRow(g, v);
                if (q < 0 || q >= g.span) continue;
                if (g.glowMask[horiz ? size_t(q) * g.w + u : size_t(u) * g.w + q] > 0.5f) {
                    clear[size_t(u)] = float(-v);
                    break;
                }
            }
        }
        // A light is one thing: the least clearance anywhere near it along the edge.
        for (float& c : clear) c = -c;
        slidingMax1(clear, n, std::max(2, int(3.f * unit)));
        for (float& c : clear) c = -c;
    }

    // Most of the strip isn't a light at all (it counts for nothing), and
    // then, for any ordinary pixel, what it adds below is exactly zero: those
    // are skipped. (Not the odd ones, enormous or not a number: they are left
    // to come out however they always did.)
    const bool skipDark = std::isfinite(startPx);
    for (int u = 0; u < n; ++u) {
        float acc[3] = {0, 0, 0}, accL = 0.f, accX = 0.f, accB = 0.f;
        for (int v = v0; v <= v1; ++v) {
            const int q = bandRow(g, v);
            if (q < 0 || q >= g.span) continue;
            const int x = horiz ? u : q, yv = horiz ? q : u;
            const float k = g.weight[size_t(yv) * g.w + x];
            const float* p = g.in.row(g.upSign > 0 ? g.h - 1 - yv : yv) + size_t(x) * 4;
            if (k == 0.f && skipDark && std::fabs(p[0]) <= 4.f && std::fabs(p[1]) <= 4.f && std::fabs(p[2]) <= 4.f)
                continue;
            const float fv = float(v);
            const float onset = 1.f - smoothstep(startPx - pixRamp, startPx, fv);
            const float beyond = std::min(fv, 0.f) - std::min(startPx - pixRamp, 0.f);
            const float wgt = onset * std::exp(std::min(beyond, 0.f) / (0.5f * reachPx));
            // The pixel's light, linear. Clipped lights have lost most of their
            // real brightness: give a source about 6x, tapering off for genuinely
            // bright scene-linear lights that still have theirs.
            float l[3];
            for (int c = 0; c < 3; ++c) l[c] = encodings::decode(p[c], g.encoding);
            const float lum = 0.2126f * l[0] + 0.7152f * l[1] + 0.0722f * l[2];
            const float boost = 6.f / (1.f + std::max(lum, 0.f) / 16.f);
            float S[3];
            for (int c = 0; c < 3; ++c) S[c] = std::max(l[c], 0.f) * k * boost;
            for (int c = 0; c < 3; ++c) acc[c] += S[c] * wgt;
            const float ls = (0.2126f * S[0] + 0.7152f * S[1] + 0.0722f * S[2]) * wgt;
            accL += ls;
            accX += ls * std::max(startPx - fv, 0.f);  // how far past where it starts to flare
            accB += ls * (1.f - std::min(std::max((marginPx + fv) / tailPx, 0.f), 1.f));
        }
        for (int c = 0; c < 3; ++c) prof[size_t(u) * 3 + c] = acc[c] / (0.5f * reachPx);
        exitRaw[size_t(u)] = accL > 0.f ? std::min(accX / accL / (0.7f * reachPx), 1.f) : 0.f;
        edgePhase[size_t(u)] = accL > 0.f ? accB / accL : 0.f;
    }

    if (wait) {
        // The flare builds up over Onset of travel once the glow has cleared the
        // edge. Its life runs from there to the light leaving the picture.
        const float we = std::min(L.waitExit, 1.f);
        const float lifePx = rampPx + 0.5f * reachPx;
        for (int u = 0; u < n; ++u) {
            const float c = clear[size_t(u)];
            const float keep = 1.f - we * (1.f - smoothstep(0.f, rampPx, c));
            for (int k = 0; k < 3; ++k) prof[size_t(u) * 3 + k] *= keep;
            exitRaw[size_t(u)] = std::max(std::min(std::max(c / lifePx, 0.f), 1.f), edgePhase[size_t(u)]);
        }
    }
    // No light at this edge (most edges, most frames): the flare would add
    // exactly nothing to any pixel, so it isn't built at all.
    if (ordinary(L, time)) {
        bool any = false;
        for (float p : prof) any = any || p != 0.f;
        if (!any) {
            fl.dark = true;
            return fl;
        }
    }
    const float fan = L.shape == kBeam ? 0.f : L.fan;  // a beam doesn't widen
    std::vector<float> lum(n), lumU(n);
    for (int u = 0; u < n; ++u) {
        const float* p = &prof[size_t(u) * 3];
        lum[u] = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        lumU[u] = lum[u] * float(u);
    }
    if (L.exitTint[0] != 1.f || L.exitTint[1] != 1.f || L.exitTint[2] != 1.f) {
        // Where along the edge: the exit amount, averaged over what feeds each point.
        std::vector<float> lx(n);
        for (int u = 0; u < n; ++u) lx[u] = lum[u] * exitRaw[size_t(u)];
        const float r = std::max(2.f, fl.spreadPx + 0.5f * fan * fl.depthPx);
        const std::vector<float> a1 = blur1(lx, n, r), a0 = blur1(lum, n, r);
        fl.exitProf.resize(n);
        for (int u = 0; u < n; ++u) fl.exitProf[size_t(u)] = a0[u] > 1e-9f ? a1[u] / a0[u] : 0.f;
    }
    for (int k = 0; k < K; ++k) {
        const float d = fl.maxD * k / (K - 1);
        const float r0 = fl.spreadPx + fan * d;
        if (L.shape == kPlume || L.shape == kBeam) {
            const float r[3] = {r0 * fl.chanScale[0], r0 * fl.chanScale[1], r0 * fl.chanScale[2]};
            fl.levels.push_back(blurChannels(prof, n, r));
        }
        if (L.streaks > 0.f && fan > 0.f && L.shape != kPinch) {
            fl.den.push_back(blur1(lum, n, std::max(r0, 2.f)));
            fl.num.push_back(blur1(lumU, n, std::max(r0, 2.f)));
        }
    }
    fl.farFall = std::max(1.f, 0.6f * fl.depthPx);
    fl.frameH = float(g.h);
    fl.time = time;
    fl.seed = seed;
    if (L.veil > 0.f) {
        // Veiling glare: the light spread very wide and low, reaching further in.
        fl.veil = blurProfile(prof, n, 0.6f * fl.depthPx + 2.f * fl.spreadPx + 0.05f * g.h);
        fl.veilFall = 1.5f * fl.depthPx;
    }
    if (L.shape == kPinch) {
        fl.pinchPx = std::min(std::max(L.pinch, -40.f), 100.f) * unit;  // negative: beyond the edge
        fl.leanTan = std::tan(std::min(std::max(L.lean, -60.f), 60.f) * 3.14159265f / 180.f);
        fl.neckHw = std::max(1.f, 0.5f * fl.spreadPx);
        fl.halfPerp = std::max(1.f, 0.5f * float(g.span));
        // Lights along the edge: runs of the profile, merged when closer than the neck.
        float mx = 0.f;
        for (int u = 0; u < n; ++u) mx = std::max(mx, lum[u]);
        const float thr = std::max(mx * 1e-3f, 1e-7f);
        const int gap = std::max(1, int(fl.neckHw));
        for (int u = 0; u < n;) {
            if (lum[u] <= thr) { ++u; continue; }
            Flare::Src sr{0.f, {0.f, 0.f, 0.f}, 0.f, 0.f, 1.f, 1.f};
            float sl = 0.f, slu = 0.f, slx = 0.f;
            int last = u;
            for (; u < n && u - last <= gap; ++u) {
                if (lum[u] <= thr) continue;
                last = u;
                for (int c = 0; c < 3; ++c) sr.e[c] += prof[size_t(u) * 3 + c];
                sl += lum[u];
                slu += lum[u] * float(u);
                slx += lum[u] * exitRaw[size_t(u)];
            }
            if (sl <= 0.f) continue;
            // A broken pixel (not a number, or infinite) in the light makes it
            // a light with no position: there is nothing to aim a fan from.
            if (!std::isfinite(sl) || !std::isfinite(slu) || !std::isfinite(slx) || !std::isfinite(sr.e[0]) ||
                !std::isfinite(sr.e[1]) || !std::isfinite(sr.e[2]))
                continue;
            sr.cen = slu / sl;
            sr.exit = slx / sl;
            // Aim: light from the lens reaches the edge travelling outward from the
            // frame's centre; the edge reflects it back in, keeping its travel along
            // the edge, so the flare tilts away from the centre line by
            // (offset along the edge) / (half the frame across).
            sr.lean = fl.leanTan + L.aim * (0.5f * float(n) - sr.cen) / fl.halfPerp;
            // Evolve: starts thin and short, grows as the light gets clear of the
            // edge, then shortens and narrows at the end of its life.
            const float ev = std::min(std::max(L.evolve, 0.f), 1.f), x = sr.exit;
            const float dying = smoothstep(0.6f, 1.f, x);
            sr.len = 1.f + ev * ((0.5f + 0.5f * smoothstep(0.f, 0.4f, x)) * (1.f - 0.5f * dying) - 1.f);
            sr.wid = 1.f + ev * ((0.45f + 0.55f * smoothstep(0.f, 0.35f, x)) * (1.f - 0.35f * dying) - 1.f);
            fl.srcs.push_back(sr);
        }
        std::sort(fl.srcs.begin(), fl.srcs.end(), [](const Flare::Src& a, const Flare::Src& b) {
            return a.e[0] + a.e[1] + a.e[2] > b.e[0] + b.e[1] + b.e[2];
        });
        if (fl.srcs.size() > 16) fl.srcs.resize(16);
        float ew = 0.f, ex = 0.f;
        for (const Flare::Src& sr : fl.srcs) {
            const float e = sr.e[0] + sr.e[1] + sr.e[2];
            ew += e;
            ex += e * sr.exit;
        }
        fl.meanExit = ew > 0.f ? ex / ew : 0.f;
        // Shimmer also moves the flare itself: every frame is a fresh exposure
        // off a rough edge, so its direction, length and width never sit still.
        const float tw = time * L.shimmerSpeed * 0.5f;
        for (size_t i = 0; i < fl.srcs.size(); ++i) {
            Flare::Src& sr = fl.srcs[i];
            const float y = 7.f * float(i) + 10.f * float(g.e) + 0.5f;
            sr.lean += sh * 0.1f * (2.f * valueNoise2(tw, y, seed + 211u) - 1.f);
            sr.len *= 1.f + sh * 0.3f * (2.f * valueNoise2(tw + 31.7f, y, seed + 212u) - 1.f);
            sr.wid *= 1.f + sh * 0.3f * (2.f * valueNoise2(tw + 77.3f, y, seed + 213u) - 1.f);
        }
        if (L.streaks > 0.f) {
            // A few big rays (Streak Detail 0) to many fine ones (1), shimmering.
            const float lobes = 3.f + 30.f * std::min(std::max(L.streakDetail, 0.f), 1.f);
            const float tSh = time * L.shimmerSpeed * 0.15f;
            fl.rays.resize(Flare::kRays);
            for (int i = 0; i < Flare::kRays; ++i) {
                const float rho = -2.f + 4.f * i / (Flare::kRays - 1);
                float acc = 0.f, norm = 0.f;
                for (int o = 0; o < 3; ++o) {
                    const float fq = float(1 << o), a = 1.f / fq;
                    const float x = (rho * 0.5f * lobes + 100.f * g.e) * fq;
                    const float st = valueNoise2(x, 0.f, seed + 17u * o);
                    const float mv = valueNoise2(x * 1.31f + 57.f, tSh * fq, seed + 101u + 17u * o);
                    acc += a * (st + (mv - st) * sh);
                    norm += a;
                }
                fl.rays[size_t(i)] = acc / norm;
            }
        }
        fl.glow = blurProfile(prof, n, std::max(1.f, fl.spreadPx * 0.4f));
        return fl;
    }
    if (L.shape == kBlade) {
        const std::vector<float> soft = blurProfile(prof, n, std::max(0.f, L.bladeSoftness * unit));
        fl.cum.assign(size_t(n + 1) * 3, 0.f);
        for (int u = 0; u < n; ++u)
            for (int c = 0; c < 3; ++c) fl.cum[size_t(u + 1) * 3 + c] = fl.cum[size_t(u) * 3 + c] + soft[size_t(u) * 3 + c];
    }
    if (L.streaks > 0.f) {
        // 3 octaves of value noise along the edge (the gate's nicks and
        // roughness), blended toward a moving pattern by Shimmer.
        const float spacing = std::max(1.f, g.h * 0.05f * std::pow(0.1f, std::min(std::max(L.streakDetail, 0.f), 1.f)));
        const float tSh = time * L.shimmerSpeed * 0.15f;
        std::vector<float> tex(n);
        for (int u = 0; u < n; ++u) {
            float acc = 0.f, norm = 0.f;
            for (int o = 0; o < 3; ++o) {
                const float fq = float(1 << o), a = 1.f / fq;
                const float x = (u + 1000.f * g.e) / spacing * fq;
                const float st = valueNoise2(x, 0.f, seed + 17u * o);
                const float mv = valueNoise2(x * 1.31f + 57.f, tSh * fq, seed + 101u + 17u * o);
                acc += a * (st + (mv - st) * sh);
                norm += a;
            }
            tex[u] = acc / norm;
        }
        for (int k = 0; k < K; ++k) {
            const float d = fl.maxD * k / (K - 1);
            // Radiating streaks spread by themselves; soften them just a little.
            fl.streak.push_back(blur1(tex, n, (fan > 0.f ? 0.12f : 0.3f) * std::max(fan, 0.3f) * d));
        }
    }
    fl.glow = blurProfile(prof, n, std::max(1.f, fl.spreadPx * 0.4f));
    return fl;
}


}  // namespace

namespace {
// Source mask: signed distance in pixels from the shape's edge (negative
// inside) at a point in visual coordinates.
float maskDistance(const Settings& s, int w, int h, float x, float y) {
    const float cx = s.maskX / 100.f * w, cy = s.maskY / 100.f * h;
    const float rx = std::max(1.f, 0.5f * s.maskW / 100.f * w), ry = std::max(1.f, 0.5f * s.maskH / 100.f * h);
    if (s.maskMode == 2) return std::max(std::fabs(x - cx) - rx, std::fabs(y - cy) - ry);
    const float dx = (x - cx) / rx, dy = (y - cy) / ry;
    return (std::sqrt(dx * dx + dy * dy) - 1.f) * std::min(rx, ry);
}
// How much a pixel counts (0..1).
float maskWeight(const Settings& s, int w, int h, int x, int y, float alpha) {
    float m = 1.f;
    if (s.maskMode == 1 || s.maskMode == 2) {
        const float soft = std::max(0.f, s.maskSoft) * h / 100.f;
        m = 1.f - smoothstep(-0.5f * soft, 0.5f * soft + 1e-3f, maskDistance(s, w, h, x + 0.5f, y + 0.5f));
    } else if (s.maskMode == 3) {
        m = std::min(std::max(alpha, 0.f), 1.f);
    } else {
        return 1.f;
    }
    return s.maskInvert ? 1.f - m : m;
}
}  // namespace

void render(const float* inPx, std::ptrdiff_t inRowBytes, int w, int h, const Settings& s, float* outPx,
            std::ptrdiff_t outRowBytes) {
    if (w <= 0 || h <= 0) return;
    const Rows in{reinterpret_cast<const char*>(inPx), inRowBytes};
    const auto outRow = [&](int y) {
        return reinterpret_cast<float*>(reinterpret_cast<char*>(outPx) + std::ptrdiff_t(y) * outRowBytes);
    };
    const bool scene = encodings::isSceneReferred(s.encoding);
    const auto vis = [&](int row) { return s.upSign > 0 ? h - 1 - row : row; };  // row -> visual y (0 = top)

    // The gate, in visual pixel coordinates.
    const float f = std::min(std::max(s.crop, 0.f), 60.f) / 100.f;
    const float gx0 = w * f / 2, gx1 = w - gx0, gy0 = h * f / 2, gy1 = h - gy0;
    const float unit = h / 100.f;  // percentages of frame height

    // One flare per edge per Look (A and/or B of that edge's pair): which
    // ones, and how far in from each side of the frame they read their lights
    // (and, for Wait for Exit, look for glow).
    struct Wanted {
        Look L;
        float weight;
        unsigned seed;
    };
    std::vector<Wanted> wanted[4];
    FlareGeom geom[4];
    long long lightDepth[4] = {0, 0, 0, 0}, glowDepth[4] = {0, 0, 0, 0};
    bool anyGlow = false;
    for (int e = 0; e < 4; ++e) {
        if (!s.edges[e]) continue;
        const EdgePair& pr = s.pair[e < 2 ? 0 : 1];
        const float b = std::min(std::max(pr.blend, 0.f), 1.f);
        const bool horiz = e == kTop || e == kBottom;
        FlareGeom& g = geom[e];
        g.e = e;
        g.n = horiz ? w : h;
        g.span = horiz ? h : w;
        g.edgePos = e == kTop ? gy0 : e == kBottom ? gy1 : e == kLeft ? gx0 : gx1;
        g.inward = (e == kTop || e == kLeft) ? 1 : -1;
        g.w = w;
        g.unit = unit;
        g.h = h;
        g.in = in;
        g.encoding = s.encoding;
        g.upSign = s.upSign;
        if (b < 1.f) wanted[e].push_back({pr.a, 1.f - b, s.seed});
        if (b > 0.f) wanted[e].push_back({pr.b, b, s.seed + 7919u});
        for (const Wanted& wd : wanted[e]) {
            const Band band = bandOf(wd.L, unit);
            lightDepth[e] = std::max(lightDepth[e], bandDepth(g, band.v1));
            if (wd.L.waitExit > 0.f) {
                glowDepth[e] = std::max(glowDepth[e], bandDepth(g, band.vin));
                anyGlow = true;
            }
        }
    }

    // Each step below needs what the one before it worked out a little
    // further in (by the size of its window), so the strips are sized
    // backwards from what the flares read: the glow, then how much each pixel
    // counts as a source, then its brightness.
    const bool isolate = s.isolate > 0.f;
    const int lightR = isolate ? std::max(1, int(std::lround(s.lightSize * h / 200.f))) : 0;
    const int glowR =
        anyGlow ? std::max(2, int(std::lround(std::max(s.lightSize, 4.f) * 2.f * h / 100.f))) : 0;
    long long nearDepth[4], weightDepth[4], brightDepth[4];
    for (int e = 0; e < 4; ++e) {
        nearDepth[e] = glowDepth[e] > 0 ? glowDepth[e] + glowR : 0;
        weightDepth[e] = std::max(lightDepth[e], nearDepth[e]);
        if (s.showGate) weightDepth[e] = std::max(w, h);  // the sources are shown everywhere
        brightDepth[e] = weightDepth[e] > 0 ? weightDepth[e] + 2LL * lightR : 0;
    }
    const Ring glowRing = ringOf(w, h, glowDepth), nearRing = ringOf(w, h, nearDepth);
    const Ring weightRing = ringOf(w, h, weightDepth), brightRing = ringOf(w, h, brightDepth);

    // Per pixel, rows top-down, filled in only in the strips: how much it
    // counts as a source, and (for Wait for Exit) whether it glows.
    const size_t pixels = size_t(w) * h;
    std::unique_ptr<float[]> Wt, glowM;
    if (!brightRing.nothing()) {
        // The brightness (as encoded) of each pixel.
        std::unique_ptr<float[]> V(new float[pixels]);
        Wt.reset(new float[pixels]);
        parallelFor(h, [&](int yv) {
            const float* p = in.row(vis(yv));
            brightRing.runs(yv, [&](int xa, int xb) {
                for (int x = xa; x < xb; ++x) {
                    float l[3];
                    for (int c = 0; c < 3; ++c) l[c] = encodings::decode(p[x * 4 + c], s.encoding);
                    const float lum = 0.2126f * l[0] + 0.7152f * l[1] + 0.0722f * l[2];
                    const size_t j = size_t(yv) * w + x;
                    V[j] = encodings::encode(std::max(lum, 0.f), s.encoding);
                    if (isolate) Wt[j] = V[j];
                }
            });
        });
        // Isolate Lights: a morphological top-hat. Opening (min filter, then max
        // filter, both wider than a light) removes every bright feature smaller
        // than a light and keeps big ones, walls included, right up to their
        // edges. What the opening removed is what counts as a light. (The
        // opened picture is in Wt until the weights replace it, just below.)
        if (isolate) {
            slidingExtreme(Wt.get(), brightRing, lightR, false);
            slidingExtreme(Wt.get(), brightRing, lightR, true);
        }
        parallelFor(h, [&](int yv) {
            const float* p = in.row(vis(yv));
            weightRing.runs(yv, [&](int xa, int xb) {
                for (int x = xa; x < xb; ++x) {
                    const size_t j = size_t(yv) * w + x;
                    float k = smoothstep(s.threshold - s.knee, s.threshold + s.knee, V[j]);
                    if (s.maskMode != 0) k *= maskWeight(s, w, h, x, yv, p[x * 4 + 3]);
                    if (isolate) {
                        const float tophat = V[j] - Wt[j];  // how much it stands out as a small light
                        k *= 1.f - s.isolate + s.isolate * smoothstep(0.03f, 0.15f, tophat);
                    }
                    Wt[j] = k;
                }
            });
        });
        // A light's glow: anything still fairly bright close to a light (its bloom
        // and halo), for Wait for Exit.
        if (anyGlow) {
            glowM.reset(new float[pixels]);
            parallelFor(h, [&](int yv) {
                nearRing.runs(yv, [&](int xa, int xb) {
                    std::copy(&Wt[size_t(yv) * w + xa], &Wt[size_t(yv) * w + xb], &glowM[size_t(yv) * w + xa]);
                });
            });
            slidingExtreme(glowM.get(), nearRing, glowR, true);
            parallelFor(h, [&](int yv) {
                glowRing.runs(yv, [&](int xa, int xb) {
                    for (int x = xa; x < xb; ++x) {
                        const size_t j = size_t(yv) * w + x;
                        glowM[j] = smoothstep(0.1f, 0.4f, glowM[j]) *
                                   smoothstep(0.3f * s.threshold, 0.45f * s.threshold, V[j]);
                    }
                });
            });
        }
    }

    // The flares, built side by side (each is a small job). Each also works
    // out, once, what is the same along a whole row (top and bottom) or column
    // (left and right) of the picture. The ones with no light are dropped.
    struct Job {
        int e;
        const Wanted* wd;
        Flare fl;
    };
    std::vector<Job> jobs;
    for (int e = 0; e < 4; ++e) {
        geom[e].weight = Wt.get();
        geom[e].glowMask = glowM.get();
        for (const Wanted& wd : wanted[e]) jobs.push_back({e, &wd, Flare()});
    }
    parallelFor(int(jobs.size()), [&](int j) {
        Job& job = jobs[size_t(j)];
        const int e = job.e;
        job.fl = buildFlare(job.wd->L, job.wd->weight, geom[e], s.time, job.wd->seed);
        if (job.fl.dark) return;
        // (the gate's edges fall between pixels: the first row or column
        // inside the bottom / right edge would otherwise come out negative)
        job.fl.prepare(e == kTop || e == kBottom ? h : w, [&](int i) {
            return std::max(0.f, e == kTop ? i - gy0 : e == kBottom ? gy1 - 1 - i : e == kLeft ? i - gx0 : gx1 - 1 - i);
        });
    });
    std::vector<Flare> flares[4];
    for (Job& job : jobs)
        if (!job.fl.dark) flares[job.e].push_back(std::move(job.fl));
    glowM.reset();
    if (!s.showGate) Wt.reset();

    // Composite in linear light. Film: scene-referred footage tops out around
    // 6 stops over mid grey, like FilmFlash's negative.
    const float filmW = 0.18f * 64.f;
    // Row y of the picture with its flares, before the crop: pixels xa to
    // xb - 1, written at d[x * 4].
    const auto flaredRow = [&](int y, int xa, int xb, float* d) {
        const int yv = vis(y);
        const float* src = in.row(y);
        for (int x = xa; x < xb; ++x) {
            const bool inside = x >= gx0 && x < gx1 && yv >= gy0 && yv < gy1;
            float add[3] = {0, 0, 0};
            if (inside) {
                for (int e = 0; e < 4; ++e) {
                    if (flares[e].empty()) continue;
                    const bool horiz = e == kTop || e == kBottom;
                    const int u = horiz ? x : yv, at = horiz ? yv : x;
                    for (const Flare& fl : flares[e]) fl.eval(u, at, add);
                }
                if (s.composite == kFilm) {
                    // On film, a brighter flare is a whiter one: as the exposure climbs,
                    // the dye layers bleed into each other and the colour washes out
                    // toward white, rather than staying a saturated, crunchy colour.
                    const float la = 0.2126f * add[0] + 0.7152f * add[1] + 0.0722f * add[2];
                    if (la > 0.f) {
                        const float ao = scene ? la / filmW : la;  // in odds, like the negative
                        const float keep = 1.f / (1.f + ao / 0.35f);
                        for (int c = 0; c < 3; ++c) add[c] = std::max(0.f, la + (add[c] - la) * keep);
                    }
                }
            }
            for (int c = 0; c < 3; ++c) {
                float l = encodings::decode(src[x * 4 + c], s.encoding);
                const float a = add[c] > 0.f && std::isfinite(add[c]) ? add[c] : 0.f;
                if (s.composite == kFilm) {
                    // The flare is extra exposure on the negative: added in odds
                    // space and brought back through a soft shoulder, so it glows
                    // into the highlights and never flattens out into clipped white.
                    if (scene) {
                        const float o = std::max(l, 0.f) / filmW, o2 = o + a / filmW;
                        l = filmW * (1.f + o) * o2 / (1.f + o2);
                    } else {
                        const float tv = std::min(std::max(l, 0.f), 0.99995f);
                        const float o2 = tv / (1.f - tv) + a;
                        l = o2 / (1.f + o2);
                    }
                } else if (s.composite == kScreen && !scene) {
                    l = 1.f - (1.f - std::min(std::max(l, 0.f), 1.f)) * (1.f - std::min(a, 1.f));
                } else {
                    l += a;  // Add (and Screen on scene-referred footage)
                }
                if (s.showGate) {
                    if (!inside) l *= 0.35f;
                    if (s.maskMode != 0) {
                        // Outside the source mask: dimmer; its outline in green.
                        if (maskWeight(s, w, h, x, yv, src[x * 4 + 3]) < 0.5f) l *= 0.55f;
                        if ((s.maskMode == 1 || s.maskMode == 2) &&
                            std::fabs(maskDistance(s, w, h, x + 0.5f, yv + 0.5f)) < 1.5f)
                            l = c == 1 ? 1.f : 0.1f;
                    }
                    // Sources in magenta, as strongly as they count.
                    const float kk = Wt[size_t(yv) * w + x];
                    const float mag = c == 1 ? 0.05f : 0.9f;
                    l += (mag - l) * std::min(kk * 1.2f, 1.f);
                    const bool border = std::fabs(x - gx0) < 1.5f || std::fabs(x - gx1) < 1.5f ||
                                        std::fabs(yv - gy0) < 1.5f || std::fabs(yv - gy1) < 1.5f;
                    if (border) l = c == 0 ? 1.f : 0.f;
                }
                d[x * 4 + c] = encodings::encode(l, s.encoding);
            }
            d[x * 4 + 3] = src[x * 4 + 3];
        }
    };

    if (!s.cropOutput || s.showGate || f <= 0.f) {
        parallelFor(h, [&](int y) { flaredRow(y, 0, w, outRow(y)); });
        return;
    }
    // Scale the gate up to fill the frame (bilinear). Each output row is a
    // mix of two flared rows, and going down the picture the next one reuses
    // one of them, so only two rows are ever held, not a second whole frame:
    // each band of output rows works its own way down.
    const float sx = (gx1 - gx0) / w, sy = (gy1 - gy0) / h;
    const auto sourceX = [&](int x) { return std::min(std::max(gx0 + (x + 0.5f) * sx - 0.5f, 0.f), float(w - 1)); };
    // The columns the crop reads: the rest of each flared row is never made.
    const int xFirst = int(sourceX(0)), xEnd = std::min(int(sourceX(w - 1)) + 1, w - 1) + 1;
    const int bandRows = 32;
    parallelFor((h + bandRows - 1) / bandRows, [&](int band) {
        std::vector<float> two(size_t(w) * 8);
        float* held[2] = {two.data(), two.data() + size_t(w) * 4};
        int heldRow[2] = {-1, -1};
        // Flared row `row`; `other` is the row that must stay held with it.
        const auto flared = [&](int row, int other) -> const float* {
            if (heldRow[0] == row) return held[0];
            if (heldRow[1] == row) return held[1];
            const int slot = heldRow[0] == other ? 1 : 0;
            flaredRow(row, xFirst, xEnd, held[slot]);
            heldRow[slot] = row;
            return held[slot];
        };
        for (int y = band * bandRows, end = std::min(h, y + bandRows); y < end; ++y) {
            float* d = outRow(y);
            const float fy = std::min(std::max(gy0 + (y + 0.5f) * sy - 0.5f, 0.f), float(h - 1));
            const int y0 = int(fy), y1 = std::min(y0 + 1, h - 1);
            const float ty = fy - y0;
            const float* r0 = flared(y0, y1);
            const float* r1 = flared(y1, y0);
            for (int x = 0; x < w; ++x) {
                const float fx = sourceX(x);
                const int x0 = int(fx), x1 = std::min(x0 + 1, w - 1);
                const float tx = fx - x0;
                const float* a = r0 + x0 * 4;
                const float* b = r0 + x1 * 4;
                const float* c = r1 + x0 * 4;
                const float* e = r1 + x1 * 4;
                for (int k = 0; k < 4; ++k) {
                    float top = a[k] + (b[k] - a[k]) * tx, bot = c[k] + (e[k] - c[k]) * tx;
                    d[x * 4 + k] = top + (bot - top) * ty;
                }
            }
        }
    });
}

void render(const Image& in, const Settings& s, Image& out) {
    if (in.empty()) {
        out = in;
        return;
    }
    const std::ptrdiff_t rowBytes = std::ptrdiff_t(in.w) * 4 * sizeof(float);
    if (out.w != in.w || out.h != in.h || out.px.size() != in.px.size()) out = Image(in.w, in.h);
    render(in.px.data(), rowBytes, in.w, in.h, s, out.px.data(), rowBytes);
}

const char* lookName(int preset) {
    static const char* const names[kLookCount] = {"Custom", "Soft Haze", "Thin Streak", "Cool Column",
                                                  "Blue Blade", "Side Blast"};
    return preset >= 0 && preset < kLookCount ? names[preset] : "Custom";
}

Look presetLook(int preset, const Look& custom) {
    Look L;  // defaults are Soft Haze
    auto set = [](Look& l, int shape, float in, float start, float reach, float depth, float spread, float fan,
                  float glow, float streaks, float detail, float shimmer, float core, float fringe,
                  float r, float g, float b, float srcCol) {
        l.shape = shape; l.intensity = in; l.flareStart = start; l.reach = reach; l.depth = depth;
        l.spread = spread; l.fan = fan; l.edgeGlow = glow; l.streaks = streaks; l.streakDetail = detail;
        l.shimmer = shimmer; l.core = core; l.fringe = fringe;
        l.tint[0] = r; l.tint[1] = g; l.tint[2] = b; l.sourceColour = srcCol;
    };
    switch (preset) {
        case kSoftHaze:  // a soft, streaky plume in the lights' own colour
            set(L, kPlume, 1.f, 0.f, 6.f, 14.f, 2.5f, 0.6f, 0.35f, 0.5f, 0.5f, 0.3f, 0.4f, 0.3f, 1, 1, 1, 1);
            break;
        case kThinStreak:  // Road to Perdition: a long, thin streak straight in from the side
            set(L, kBeam, 0.45f, 0.f, 8.f, 30.f, 0.6f, 0.f, 0.15f, 0.5f, 0.7f, 0.3f, 0.35f, 0.2f, 1.f, 0.95f, 0.88f, 0.6f);
            break;
        case kCoolColumn:  // a cool column dropping straight down from the top
            set(L, kBeam, 1.f, 0.f, 8.f, 25.f, 3.f, 0.05f, 0.25f, 0.45f, 0.45f, 0.3f, 0.25f, 0.25f, 0.6f, 0.85f, 1.f, 0.f);
            break;
        case kBlueBlade:  // a hard-edged blue wedge, leaning a little
            set(L, kBlade, 1.f, -0.5f, 9.f, 20.f, 2.5f, 0.3f, 0.2f, 0.5f, 0.6f, 0.35f, 0.5f, 0.4f, 0.45f, 0.7f, 1.f, 0.f);
            L.bladeAngle = 8.f;
            L.bladeSoftness = 0.4f;
            break;
        case kSideBlast:  // Gummo, matched frame by frame: once the light and its glow have left the
                          // frame, a thin violet streak builds over a few frames into a long wedge of
                          // rays converging on a hot point at the edge, aimed where the edge reflects
                          // the light; then it shortens and goes teal. It never sits still.
            set(L, kPinch, 1.2f, 0.f, 10.f, 20.f, 3.f, 0.75f, 0.f, 1.5f, 0.3f, 0.8f, 0.6f, 0.2f, 0.08f, 0.5f, 1.f, 0.f);
            L.onset = 7.f;
            L.waitExit = 1.f;
            L.pinch = 1.5f;
            L.lean = 0.f;
            L.aim = 0.6f;
            L.evolve = 1.f;
            L.hueDrift = -50.f;
            L.saturation = 0.8f;
            L.farTint[0] = 0.5f; L.farTint[1] = 0.55f; L.farTint[2] = 1.f;
            L.veil = 0.2f;
            L.shimmerSpeed = 4.f;
            break;
        default:
            return custom;
    }
    return L;
}

}  // namespace gate
