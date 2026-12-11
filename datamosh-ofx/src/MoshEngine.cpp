#include "MoshEngine.h"

#include <mutex>
#include <exception>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>

namespace mosh {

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

void copyImage(const ImageRef& src, Image& dst) {
    if (src.empty()) {
        dst = Image();
        return;
    }
    const size_t rowFloats = size_t(src.w) * 4;
    if (dst.w == src.w && dst.h == src.h && dst.px.size() == rowFloats * size_t(src.h)) {
        // Memory that's already there: the rows can go across in parallel.
        const int band = 64;
        parallelFor((src.h + band - 1) / band, [&](int b) {
            for (int y = b * band, ye = std::min(src.h, y + band); y < ye; ++y)
                std::memcpy(dst.row(y), src.row(y), rowFloats * sizeof(float));
        });
        return;
    }
    dst.w = src.w;
    dst.h = src.h;
    if (src.stride == std::ptrdiff_t(rowFloats * sizeof(float))) {
        // Rows packed end to end: one pass (not zeroed first, then written again).
        dst.px.assign(src.data, src.data + rowFloats * size_t(src.h));
        return;
    }
    dst.px.resize(rowFloats * size_t(src.h));
    for (int y = 0; y < src.h; ++y) std::memcpy(dst.row(y), src.row(y), rowFloats * sizeof(float));
}

void shrink(const ImageRef& src, int factor, Image& dst) {
    if (factor <= 1 || src.empty()) {
        copyImage(src, dst);
        return;
    }
    const int w = (src.w + factor - 1) / factor, h = (src.h + factor - 1) / factor;
    if (dst.w != w || dst.h != h || dst.px.size() != size_t(w) * size_t(h) * 4) dst = Image(w, h);
    parallelFor(h, [&](int y) {
        float* o = dst.row(y);
        const int y0 = y * factor, y1 = std::min(src.h, y0 + factor);
        for (int x = 0; x < w; ++x, o += 4) {
            const int x0 = x * factor, x1 = std::min(src.w, x0 + factor);
            float sum[4] = {0.f, 0.f, 0.f, 0.f};
            int n[4] = {0, 0, 0, 0};
            for (int sy = y0; sy < y1; ++sy) {
                const float* s = src.row(sy) + size_t(x0) * 4;
                for (int sx = x0; sx < x1; ++sx, s += 4)
                    for (int c = 0; c < 4; ++c)
                        if (std::isfinite(s[c])) {
                            sum[c] += s[c];
                            ++n[c];
                        }
            }
            for (int c = 0; c < 4; ++c) o[c] = n[c] ? sum[c] / float(n[c]) : 0.f;
        }
    });
}

void enlargeRow(const ImageRef& src, int factor, int y, int outW, float* out) {
    if (src.empty() || outW <= 0) return;
    const float inv = 1.f / float(std::max(factor, 1));
    // Pixel centres: output pixel x sits at (x + 0.5) / factor - 0.5 in src.
    auto at = [&](int i, int n, int& i0, int& i1, float& f) {
        const float p = std::min(std::max((float(i) + 0.5f) * inv - 0.5f, 0.f), float(n - 1));
        i0 = int(p);
        i1 = std::min(i0 + 1, n - 1);
        f = p - float(i0);
    };
    int ya, yb, xa, xb;
    float fy, fx;
    at(y, src.h, ya, yb, fy);
    const float* ra = src.row(ya);
    const float* rb = src.row(yb);
    for (int x = 0; x < outW; ++x, out += 4) {
        at(x, src.w, xa, xb, fx);
        const float* a0 = ra + size_t(xa) * 4;
        const float* a1 = ra + size_t(xb) * 4;
        const float* b0 = rb + size_t(xa) * 4;
        const float* b1 = rb + size_t(xb) * 4;
        for (int c = 0; c < 4; ++c) {
            const float top = a0[c] + (a1[c] - a0[c]) * fx;
            const float bot = b0[c] + (b1[c] - b0[c]) * fx;
            out[c] = top + (bot - top) * fy;
        }
    }
}

namespace {

// ------------------------------------------------------------ randomness

inline uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}
inline uint64_t hashN(uint64_t a, uint64_t b, uint64_t c = 0, uint64_t d = 0, uint64_t e = 0) {
    return mix64(mix64(mix64(mix64(mix64(a) ^ b) ^ c) ^ d) ^ e);
}
// Uniform [0, 1).
inline float rnd(uint64_t a, uint64_t b, uint64_t c = 0, uint64_t d = 0, uint64_t e = 0) {
    return float(hashN(a, b, c, d, e) >> 40) * (1.f / 16777216.f);
}

// ------------------------------------------------------------ luma planes

struct Plane {
    int w = 0, h = 0;
    // Not a vector: that would zero the memory first, and every value is
    // written before it is read.
    std::unique_ptr<float[]> v;
    Plane() = default;
    Plane(int w_, int h_) : w(w_), h(h_), v(new float[size_t(w_) * h_]) {}
    float* row(int y) { return v.get() + size_t(y) * w; }
    const float* row(int y) const { return v.get() + size_t(y) * w; }
    float at(int x, int y) const { return v[size_t(y) * w + x]; }
};

// Rows per task where a whole frame is worked through in parallel.
const int kBand = 16;

Plane lumaOf(const ImageRef& img) {
    Plane p(img.w, img.h);
    parallelFor((img.h + kBand - 1) / kBand, [&](int b) {
        for (int y = b * kBand, ye = std::min(img.h, y + kBand); y < ye; ++y) {
            const float* s = img.row(y);
            float* d = p.row(y);
            for (int x = 0; x < img.w; ++x, s += 4) {
                // Rec.709 luma; clamp so super-whites don't dominate the match.
                float l = 0.2126f * s[0] + 0.7152f * s[1] + 0.0722f * s[2];
                d[x] = std::min(std::max(l, 0.f), 2.f);
            }
        }
    });
    return p;
}

// Half-size luma straight from the picture (even width and height): the same
// values as half(lumaOf(img)), without making the full-size luma first.
Plane lumaHalf(const ImageRef& img) {
    Plane p(img.w / 2, img.h / 2);
    parallelFor((p.h + kBand - 1) / kBand, [&](int b) {
        for (int y = b * kBand, ye = std::min(p.h, y + kBand); y < ye; ++y) {
            const float* s0 = img.row(2 * y);
            const float* s1 = img.row(2 * y + 1);
            float* d = p.row(y);
            for (int x = 0; x < p.w; ++x, s0 += 8, s1 += 8) {
                auto luma = [](const float* s) {
                    return std::min(std::max(0.2126f * s[0] + 0.7152f * s[1] + 0.0722f * s[2], 0.f), 2.f);
                };
                d[x] = 0.25f * (luma(s0) + luma(s0 + 4) + luma(s1) + luma(s1 + 4));
            }
        }
    });
    return p;
}

Plane half(const Plane& s) {
    Plane d(std::max(1, s.w / 2), std::max(1, s.h / 2));
    auto rows = [&](int ya, int yb) {
        for (int y = ya; y < yb; ++y) {
            int y0 = std::min(2 * y, s.h - 1), y1 = std::min(2 * y + 1, s.h - 1);
            for (int x = 0; x < d.w; ++x) {
                int x0 = std::min(2 * x, s.w - 1), x1 = std::min(2 * x + 1, s.w - 1);
                d.v[size_t(y) * d.w + x] =
                    0.25f * (s.at(x0, y0) + s.at(x1, y0) + s.at(x0, y1) + s.at(x1, y1));
            }
        }
    };
    // (The small levels aren't worth starting threads for.)
    if (size_t(d.w) * d.h < 200000) rows(0, d.h);
    else parallelFor((d.h + kBand - 1) / kBand, [&](int b) { rows(b * kBand, std::min(d.h, (b + 1) * kBand)); });
    return d;
}

// SAD of the block [x0,x1)x[y0,y1) in `cur` against `prev` shifted by (vx,vy).
// `limit` lets a search abandon a candidate early once it is already worse.
inline float blockSAD(const Plane& cur, const Plane& prev, int x0, int y0, int x1, int y1,
                      int vx, int vy, float limit) {
    float sad = 0.f;
    bool inside = x0 + vx >= 0 && y0 + vy >= 0 && x1 + vx <= prev.w && y1 + vy <= prev.h;
    for (int y = y0; y < y1; ++y) {
        const float* c = cur.row(y);
        if (inside) {
            const float* p = prev.row(y + vy) + vx;
            for (int x = x0; x < x1; ++x) sad += std::fabs(c[x] - p[x]);
        } else {
            int py = std::min(std::max(y + vy, 0), prev.h - 1);
            const float* p = prev.row(py);
            for (int x = x0; x < x1; ++x) {
                int px = std::min(std::max(x + vx, 0), prev.w - 1);
                sad += std::fabs(c[x] - p[px]);
            }
        }
        if (sad > limit) return sad;
    }
    return sad;
}

// A block's best vector so far, while a search tries others.
struct Pick {
    int x, y;
    float cost;  // SAD + penalty
    float sad;   // the SAD alone ...
    bool whole;  // ... if it was added up to the end, not abandoned part-way
};

// Tries (ux, uy), which carries penalty `pen`, and takes it if it costs less.
inline void tryVector(const Plane& C, const Plane& P, int x0, int y0, int x1, int y1, int ux, int uy, float pen,
                      Pick& best) {
    const float limit = best.cost - pen;
    const float sad = blockSAD(C, P, x0, y0, x1, y1, ux, uy, limit);
    const float c = sad + pen;
    if (c < best.cost) best = Pick{ux, uy, c, sad, !(sad > limit)};
}

// Where a search starts: the vector the block has, costed in full. Every pass
// over the blocks starts like this, and a vector's SAD is the same number
// every time it is added up, so if the last pass left it (`known`), it isn't
// added up again.
inline Pick startAt(const Plane& C, const Plane& P, int x0, int y0, int x1, int y1, int ux, int uy, float pen,
                    const float* known) {
    const float limit = std::numeric_limits<float>::max() - pen;
    if (known && !(*known > limit)) return Pick{ux, uy, *known + pen, *known, true};
    const float sad = blockSAD(C, P, x0, y0, x1, y1, ux, uy, limit);
    return Pick{ux, uy, sad + pen, sad, !(sad > limit)};
}

// Uniform-grid block matching over a pyramid: full search at the coarsest
// level, +-1 refinement on the way down. Returns one vector per block.
void matchGrid(const std::vector<Plane>& pc, const std::vector<Plane>& pp, int block, int range,
               int bw, int bh, std::vector<int>& vx, std::vector<int>& vy) {
    int levels = 0;
    while (levels + 1 < int(pc.size()) && (block >> (levels + 1)) >= 4) ++levels;
    const int nb = bw * bh;
    vx.assign(nb, 0);
    vy.assign(nb, 0);

    for (int l = levels; l >= 0; --l) {
        const Plane& C = pc[l];
        const Plane& P = pp[l];
        const int bs = block >> l;
        // Penalise long vectors slightly, like a codec's rate term: static and
        // flat areas keep a zero vector instead of jittering.
        const float lambda = 0.004f * bs * bs;
        const bool coarsest = (l == levels);
        const int r = coarsest ? (range + (1 << l) - 1) >> l : 1;

        parallelFor(bh, [&](int by) {
            for (int bx = 0; bx < bw; ++bx) {
                int i = by * bw + bx;
                int x0 = bx * bs, y0 = by * bs;
                int x1 = std::min(x0 + bs, C.w), y1 = std::min(y0 + bs, C.h);
                if (x0 >= C.w || y0 >= C.h) {  // block vanished at this level
                    if (!coarsest) { vx[i] *= 2; vy[i] *= 2; }
                    continue;
                }
                int cx = coarsest ? 0 : vx[i] * 2;
                int cy = coarsest ? 0 : vy[i] * 2;

                auto cost = [&](int ux, int uy, float limit) {
                    float pen = lambda * float(std::abs(ux) + std::abs(uy));
                    return blockSAD(C, P, x0, y0, x1, y1, ux, uy, limit - pen) + pen;
                };

                int bestx = cx, besty = cy;
                float best = cost(cx, cy, std::numeric_limits<float>::max());
                float area = float((x1 - x0) * (y1 - y0));
                if (coarsest && best < 0.002f * area) {  // static: skip search
                    vx[i] = 0; vy[i] = 0;
                    continue;
                }
                for (int dy = -r; dy <= r; ++dy) {
                    for (int dx = -r; dx <= r; ++dx) {
                        int ux = cx + dx, uy = cy + dy;
                        if (ux == cx && uy == cy) continue;
                        float c = cost(ux, uy, best);
                        if (c < best) { best = c; bestx = ux; besty = uy; }
                    }
                }
                vx[i] = bestx;
                vy[i] = besty;
            }
        });
    }
}

// SAD against `prev` shifted by a fractional vector (bilinear).
inline float blockSADf(const Plane& cur, const Plane& prev, int x0, int y0, int x1, int y1, float vx,
                       float vy, float limit) {
    const float flx = std::floor(vx), fly = std::floor(vy);
    const int ix = int(flx), iy = int(fly);
    const float fx = vx - flx, fy = vy - fly;
    if (fx == 0.f && fy == 0.f) return blockSAD(cur, prev, x0, y0, x1, y1, ix, iy, limit);
    const float w00 = (1.f - fx) * (1.f - fy), w10 = fx * (1.f - fy), w01 = (1.f - fx) * fy, w11 = fx * fy;
    float sad = 0.f;
    // Away from the picture's edges (nearly always) nothing needs clamping,
    // and a row's differences can be worked out side by side before they are
    // added up (in the same order as ever: the sum must not change).
    const int n = x1 - x0;
    const bool inside = n <= 64 && x0 + ix >= 0 && y0 + iy >= 0 && x1 + ix + 1 <= prev.w && y1 + iy + 1 <= prev.h;
    for (int y = y0; y < y1; ++y) {
        const float* c = cur.row(y);
        if (inside) {
            const float* cc = c + x0;
            const float* pa = prev.row(y + iy) + x0 + ix;
            const float* pb = prev.row(y + iy + 1) + x0 + ix;
            float d[64];
            for (int i = 0; i < n; ++i)
                d[i] = std::fabs(cc[i] - (w00 * pa[i] + w10 * pa[i + 1] + w01 * pb[i] + w11 * pb[i + 1]));
            for (int i = 0; i < n; ++i) sad += d[i];
        } else {
            const int ya = std::min(std::max(y + iy, 0), prev.h - 1), yb = std::min(std::max(y + iy + 1, 0), prev.h - 1);
            const float* pa = prev.row(ya);
            const float* pb = prev.row(yb);
            for (int x = x0; x < x1; ++x) {
                const int xa = std::min(std::max(x + ix, 0), prev.w - 1), xb = std::min(std::max(x + ix + 1, 0), prev.w - 1);
                sad += std::fabs(c[x] - (w00 * pa[xa] + w10 * pa[xb] + w01 * pb[xa] + w11 * pb[xb]));
            }
        }
        if (sad > limit) return sad;
    }
    return sad;
}

// Half- then quarter-pixel refinement around a whole-pixel vector (whose SAD
// the search before has usually left: `known`). Returns the SAD of the vector
// it ends on.
inline float refineSubPixel(const Plane& C, const Plane& P, int x0, int y0, int x1, int y1, float& vx, float& vy,
                            const float* known) {
    float best = known ? *known : blockSADf(C, P, x0, y0, x1, y1, vx, vy, std::numeric_limits<float>::max());
    // Leave a block that matches as well as it can alone (and flat ones).
    for (float st : {0.5f, 0.25f}) {
        float bx = vx, by = vy;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (!dx && !dy) continue;
                const float c = blockSADf(C, P, x0, y0, x1, y1, vx + dx * st, vy + dy * st, best);
                if (c < best * 0.995f) {
                    best = c;
                    bx = vx + dx * st;
                    by = vy + dy * st;
                }
            }
        vx = bx;
        vy = by;
    }
    return best;
}

// Block matching the way an encoder does it. Coarse to fine over the pyramid,
// but each level prefers the motion predicted for it (from the level above,
// and from its neighbours) unless the picture says otherwise: a block that
// can't tell where it went (sky, a wall) goes where the blocks around it go,
// so the field is coherent and the picture flows instead of tearing. Then
// quarter-pixel refinement. One vector per block, in pixels.
void flowGrid(const std::vector<Plane>& pc, const std::vector<Plane>& pp, int block, int range, int bw,
              int bh, std::vector<float>& outx, std::vector<float>& outy) {
    int levels = 0;
    while (levels + 1 < int(pc.size()) && (block >> (levels + 1)) >= 4) ++levels;
    const int nb = bw * bh;
    std::vector<int> vx(size_t(nb), 0), vy(size_t(nb), 0);
    // The SAD of each block's vector, where the pass before left it (see startAt).
    std::vector<float> sadOf(size_t(nb), 0.f);
    std::vector<uint8_t> sadKnown(size_t(nb), 0);
    auto known = [&](int i) { return sadKnown[size_t(i)] ? &sadOf[size_t(i)] : nullptr; };
    auto settle = [&](int i, const Pick& best) {
        vx[size_t(i)] = best.x;
        vy[size_t(i)] = best.y;
        sadOf[size_t(i)] = best.sad;
        sadKnown[size_t(i)] = best.whole;
    };

    for (int l = levels; l >= 0; --l) {
        const Plane& C = pc[size_t(l)];
        const Plane& P = pp[size_t(l)];
        const int bs = block >> l;
        const float lambda = 0.004f * bs * bs;   // cost of straying a pixel from the prediction
        const float lambdaN = 0.012f * bs * bs;  // ... from the neighbours' motion
        const bool coarsest = (l == levels);
        const int r = coarsest ? (range + (1 << l) - 1) >> l : 1;
        auto box = [&](int bx, int by, int& x0, int& y0, int& x1, int& y1) {
            x0 = bx * bs;
            y0 = by * bs;
            x1 = std::min(x0 + bs, C.w);
            y1 = std::min(y0 + bs, C.h);
            return x0 < C.w && y0 < C.h;
        };
        std::fill(sadKnown.begin(), sadKnown.end(), uint8_t(0));  // (another level, another picture)

        parallelFor(bh, [&](int by) {
            for (int bx = 0; bx < bw; ++bx) {
                const int i = by * bw + bx;
                int x0, y0, x1, y1;
                const int cx = coarsest ? 0 : vx[size_t(i)] * 2, cy = coarsest ? 0 : vy[size_t(i)] * 2;
                if (!box(bx, by, x0, y0, x1, y1)) {  // block vanished at this level
                    vx[size_t(i)] = cx;
                    vy[size_t(i)] = cy;
                    continue;
                }
                auto pen = [&](int ux, int uy) { return lambda * float(std::abs(ux - cx) + std::abs(uy - cy)); };
                Pick best = startAt(C, P, x0, y0, x1, y1, cx, cy, pen(cx, cy), nullptr);
                for (int dy = -r; dy <= r; ++dy)
                    for (int dx = -r; dx <= r; ++dx) {
                        if (!dx && !dy) continue;
                        tryVector(C, P, x0, y0, x1, y1, cx + dx, cy + dy, pen(cx + dx, cy + dy), best);
                    }
                settle(i, best);
            }
        });

        // Agree with the neighbours: each block may take a neighbour's vector,
        // or the neighbourhood's median, if the picture fits about as well.
        for (int pass = 0; pass < 2; ++pass) {
            const std::vector<int> ox = vx, oy = vy;
            parallelFor(bh, [&](int by) {
                for (int bx = 0; bx < bw; ++bx) {
                    const int i = by * bw + bx;
                    int x0, y0, x1, y1;
                    if (!box(bx, by, x0, y0, x1, y1)) continue;
                    int nxs[9], nys[9], n = 0;
                    for (int j = -1; j <= 1; ++j)
                        for (int k = -1; k <= 1; ++k) {
                            const int qx = bx + k, qy = by + j;
                            if (qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
                            nxs[n] = ox[size_t(qy * bw + qx)];
                            nys[n] = oy[size_t(qy * bw + qx)];
                            ++n;
                        }
                    int sx[9], sy[9];
                    std::copy(nxs, nxs + n, sx);
                    std::copy(nys, nys + n, sy);
                    std::nth_element(sx, sx + n / 2, sx + n);
                    std::nth_element(sy, sy + n / 2, sy + n);
                    const int mx = sx[n / 2], my = sy[n / 2];
                    auto pen = [&](int ux, int uy) { return lambdaN * float(std::abs(ux - mx) + std::abs(uy - my)); };
                    const int hx = ox[size_t(i)], hy = oy[size_t(i)];
                    Pick best = startAt(C, P, x0, y0, x1, y1, hx, hy, pen(hx, hy), known(i));
                    auto tryIt = [&](int ux, int uy) {
                        if (ux == best.x && uy == best.y) return;
                        tryVector(C, P, x0, y0, x1, y1, ux, uy, pen(ux, uy), best);
                    };
                    tryIt(mx, my);
                    for (int q = 0; q < n; ++q) tryIt(nxs[q], nys[q]);
                    settle(i, best);
                }
            });
        }

        // Then what an encoder does with a block that could have come from
        // anywhere (a wall, the sky): predict its vector from the blocks
        // already coded beside it and keep that unless the picture says
        // otherwise. One sweep down the frame and one back up carries the
        // motion of the surroundings right across a flat area, so the picture
        // moves as one piece instead of tearing along the area's edge.
        for (int sweep = 0; sweep < 2; ++sweep) {
            const int d = sweep ? -1 : 1;
            for (int by = sweep ? bh - 1 : 0; by >= 0 && by < bh; by += d)
                for (int bx = sweep ? bw - 1 : 0; bx >= 0 && bx < bw; bx += d) {
                    const int i = by * bw + bx;
                    int x0, y0, x1, y1;
                    if (!box(bx, by, x0, y0, x1, y1)) continue;
                    // Beside, behind, and behind-and-across: the three an encoder uses.
                    const int nq[3][2] = {{bx - d, by}, {bx, by - d}, {bx + d, by - d}};
                    int nxs[3], nys[3], n = 0;
                    for (const auto& q : nq) {
                        if (q[0] < 0 || q[1] < 0 || q[0] >= bw || q[1] >= bh) continue;
                        nxs[n] = vx[size_t(q[1] * bw + q[0])];
                        nys[n] = vy[size_t(q[1] * bw + q[0])];
                        ++n;
                    }
                    if (!n) continue;
                    int mx = nxs[0], my = nys[0];
                    if (n >= 2) {
                        auto med3 = [](int a, int b, int c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); };
                        const int cx3 = n == 3 ? nxs[2] : vx[size_t(i)], cy3 = n == 3 ? nys[2] : vy[size_t(i)];
                        mx = med3(nxs[0], nxs[1], cx3);
                        my = med3(nys[0], nys[1], cy3);
                    }
                    auto pen = [&](int ux, int uy) { return lambdaN * float(std::abs(ux - mx) + std::abs(uy - my)); };
                    const int hx = vx[size_t(i)], hy = vy[size_t(i)];
                    Pick best = startAt(C, P, x0, y0, x1, y1, hx, hy, pen(hx, hy), known(i));
                    auto tryIt = [&](int ux, int uy) {
                        if (ux == best.x && uy == best.y) return;
                        tryVector(C, P, x0, y0, x1, y1, ux, uy, pen(ux, uy), best);
                    };
                    tryIt(mx, my);
                    for (int q = 0; q < n; ++q) tryIt(nxs[q], nys[q]);
                    settle(i, best);
                }
        }
    }

    outx.assign(size_t(nb), 0.f);
    outy.assign(size_t(nb), 0.f);
    const Plane& C = pc[0];
    const Plane& P = pp[0];
    parallelFor(bh, [&](int by) {
        for (int bx = 0; bx < bw; ++bx) {
            const int i = by * bw + bx;
            float fx = float(vx[size_t(i)]), fy = float(vy[size_t(i)]);
            const int x0 = bx * block, y0 = by * block;
            const int x1 = std::min(x0 + block, C.w), y1 = std::min(y0 + block, C.h);
            // (From here on sadOf is the SAD of the refined vector.)
            if (x0 < C.w && y0 < C.h) sadOf[size_t(i)] = refineSubPixel(C, P, x0, y0, x1, y1, fx, fy, known(i));
            outx[size_t(i)] = fx;
            outy[size_t(i)] = fy;
        }
    });

    // The same prediction once more, to the quarter pixel: a flat block can't
    // refine itself, so it takes the fraction its neighbours found.
    const float lambdaF = 0.012f * block * block;
    for (int sweep = 0; sweep < 2; ++sweep) {
        const int d = sweep ? -1 : 1;
        for (int by = sweep ? bh - 1 : 0; by >= 0 && by < bh; by += d)
            for (int bx = sweep ? bw - 1 : 0; bx >= 0 && bx < bw; bx += d) {
                const int i = by * bw + bx;
                const int x0 = bx * block, y0 = by * block;
                const int x1 = std::min(x0 + block, C.w), y1 = std::min(y0 + block, C.h);
                if (x0 >= C.w || y0 >= C.h) continue;
                const int nq[3][2] = {{bx - d, by}, {bx, by - d}, {bx + d, by - d}};
                float nxs[3], nys[3];
                int n = 0;
                for (const auto& q : nq) {
                    if (q[0] < 0 || q[1] < 0 || q[0] >= bw || q[1] >= bh) continue;
                    nxs[n] = outx[size_t(q[1] * bw + q[0])];
                    nys[n] = outy[size_t(q[1] * bw + q[0])];
                    ++n;
                }
                if (!n) continue;
                float mx = nxs[0], my = nys[0];
                if (n >= 2) {
                    auto med3 = [](float a, float b, float c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); };
                    mx = med3(nxs[0], nxs[1], n == 3 ? nxs[2] : outx[size_t(i)]);
                    my = med3(nys[0], nys[1], n == 3 ? nys[2] : outy[size_t(i)]);
                }
                const float ux = outx[size_t(i)], uy = outy[size_t(i)];
                if (ux == mx && uy == my) continue;
                // Only a small step: bigger disagreements were settled above.
                if (std::fabs(ux - mx) > 1.f || std::fabs(uy - my) > 1.f) continue;
                const float here = sadOf[size_t(i)];  // (the block's own vector: its SAD is known)
                const float stay = here + lambdaF * (std::fabs(ux - mx) + std::fabs(uy - my));
                const float c = blockSADf(C, P, x0, y0, x1, y1, mx, my, stay);
                if (c < stay) {
                    outx[size_t(i)] = mx;
                    outy[size_t(i)] = my;
                    sadOf[size_t(i)] = c;  // (less than `stay`, so it was added up to the end)
                }
            }
    }
}

// Summed-area tables of luma and luma^2, for block detail in O(1). Only the
// corners the partition asks about are kept: every 8th column and row, and
// the picture's far edges. (A table with every pixel in it, in doubles, is as
// big as the frame itself.) Each number kept is the same sum, added up in the
// same order, as the full table would hold there.
struct Integral {
    int w = 0, h = 0;
    int nx = 0, ny = 0;         // columns / rows kept
    std::vector<double> s, s2;  // nx * ny
    static int kept(int n) { return n / 8 + 1 + (n % 8 ? 1 : 0); }
    // Where column (or row) v is kept: v is a multiple of 8, or the far edge n.
    static int slot(int v, int n) { return v % 8 == 0 ? v / 8 : kept(n) - 1; }
    void build(const Plane& p) {
        w = p.w; h = p.h;
        nx = kept(w); ny = kept(h);
        // Each row's running sums, noted at the kept columns (rows don't
        // depend on one another) ...
        std::vector<double> rows(size_t(h) * nx), rows2(size_t(h) * nx);
        parallelFor((h + kBand - 1) / kBand, [&](int b) {
            for (int y = b * kBand, ye = std::min(h, y + kBand); y < ye; ++y) {
                double* o = &rows[size_t(y) * nx];
                double* o2 = &rows2[size_t(y) * nx];
                o[0] = 0.0;
                o2[0] = 0.0;
                double rs = 0, rs2 = 0;
                for (int x = 0; x < w; ++x) {
                    double v = p.at(x, y);
                    rs += v; rs2 += v * v;
                    if ((x + 1) % 8 == 0 || x + 1 == w) {
                        o[slot(x + 1, w)] = rs;
                        o2[slot(x + 1, w)] = rs2;
                    }
                }
            }
        });
        // ... then added up down the picture, row after row.
        s.assign(size_t(nx) * ny, 0.0);
        s2.assign(size_t(nx) * ny, 0.0);
        std::vector<double> col(size_t(nx), 0.0), col2(size_t(nx), 0.0);
        for (int y = 0; y < h; ++y) {
            const double* o = &rows[size_t(y) * nx];
            const double* o2 = &rows2[size_t(y) * nx];
            for (int j = 0; j < nx; ++j) {
                col[size_t(j)] = col[size_t(j)] + o[j];
                col2[size_t(j)] = col2[size_t(j)] + o2[j];
            }
            if ((y + 1) % 8 == 0 || y + 1 == h) {
                std::copy(col.begin(), col.end(), s.begin() + std::ptrdiff_t(slot(y + 1, h)) * nx);
                std::copy(col2.begin(), col2.end(), s2.begin() + std::ptrdiff_t(slot(y + 1, h)) * nx);
            }
        }
    }
    float stddev(int x0, int y0, int x1, int y1) const {
        x0 = std::max(0, x0); y0 = std::max(0, y0);
        x1 = std::min(w, x1); y1 = std::min(h, y1);
        if (x1 <= x0 || y1 <= y0) return 0.f;
        auto at = [&](const std::vector<double>& t, int x, int y) { return t[size_t(slot(y, h)) * nx + slot(x, w)]; };
        double n = double(x1 - x0) * (y1 - y0);
        double a = at(s, x1, y1) - at(s, x0, y1) - at(s, x1, y0) + at(s, x0, y0);
        double b = at(s2, x1, y1) - at(s2, x0, y1) - at(s2, x1, y0) + at(s2, x0, y0);
        double var = b / n - (a / n) * (a / n);
        return float(std::sqrt(std::max(0.0, var)));
    }
};

int pow2AtLeast4(int v) {
    int p = 4;
    while (p < v && p < 64) p *= 2;
    return p;
}

// Quadtree partition of a 64 px tile, mixing block sizes around `base`.
// Detailed areas tend to split smaller, flat areas tend to stay big, and
// `variety` adds randomness on top. Seed-only randomness keeps the layout
// stable from frame to frame (except where the picture's detail changes).
void partition(int x, int y, int s, int base, float variety, uint32_t seed, const Integral& ii,
               int w, int h, std::vector<Block>& out) {
    if (x >= w || y >= h) return;
    if (s > 4) {
        float detail = std::min(1.f, ii.stddev(x, y, x + s, y + s) / 0.08f);
        float u = rnd(seed, 0xB10C, uint64_t(x), uint64_t(y), uint64_t(s));
        bool split;
        if (s > base) split = !(u < variety * 0.65f * (1.f - detail));
        else split = u < variety * (0.15f + 0.6f * detail);
        if (split) {
            int hs = s / 2;
            partition(x, y, hs, base, variety, seed, ii, w, h, out);
            partition(x + hs, y, hs, base, variety, seed, ii, w, h, out);
            partition(x, y + hs, hs, base, variety, seed, ii, w, h, out);
            partition(x + hs, y + hs, hs, base, variety, seed, ii, w, h, out);
            return;
        }
    }
    out.push_back(Block{x, y, s});
}

}  // namespace

// Motion between two pictures given as luma.
MotionField estimateOnLuma(Plane&& lumaCur, Plane&& lumaPrev, const MotionSettings& s) {
    MotionField mf;
    const struct { int w, h; } cur{lumaCur.w, lumaCur.h};

    const int range = std::max(1, s.range);
    std::vector<Plane> pc, pp;
    pc.push_back(std::move(lumaCur));
    pp.push_back(std::move(lumaPrev));
    for (int l = 0; l < 3 && (pc.back().w >> 1) >= 32 && (pc.back().h >> 1) >= 32; ++l) {
        pc.push_back(half(pc.back()));
        pp.push_back(half(pp.back()));
    }
    mf.w = cur.w;
    mf.h = cur.h;
    mf.sharp = s.codec;

    if (s.variety <= 0.f) {
        // Fixed grid: one vector per block, the cell is the block.
        const int block = std::max(4, s.block);
        mf.cell = mf.base = block;
        mf.cw = (cur.w + block - 1) / block;
        mf.ch = (cur.h + block - 1) / block;
        if (s.codec) {
            flowGrid(pc, pp, block, range, mf.cw, mf.ch, mf.dx, mf.dy);
        } else {
            std::vector<int> vx, vy;
            matchGrid(pc, pp, block, range, mf.cw, mf.ch, vx, vy);
            mf.dx.assign(vx.begin(), vx.end());
            mf.dy.assign(vy.begin(), vy.end());
        }
        mf.blocks.reserve(size_t(mf.cw) * mf.ch);
        for (int by = 0; by < mf.ch; ++by)
            for (int bx = 0; bx < mf.cw; ++bx) mf.blocks.push_back(Block{bx * block, by * block, block});
        return mf;
    }

    // Mixed sizes: guide vectors on a 16 px grid, then each leaf block of the
    // quadtree picks the best of its neighbours' guides and refines it.
    const int base = pow2AtLeast4(s.block);
    const float variety = std::min(1.f, s.variety);
    const int G = 16;
    const int gw = (cur.w + G - 1) / G, gh = (cur.h + G - 1) / G;
    std::vector<int> gx, gy;
    std::vector<float> gfx, gfy;  // (codec: the guides at quarter-pixel precision)
    if (s.codec) {
        flowGrid(pc, pp, G, range, gw, gh, gfx, gfy);
        gx.resize(gfx.size());
        gy.resize(gfy.size());
        for (size_t i = 0; i < gfx.size(); ++i) {
            gx[i] = int(std::lround(gfx[i]));
            gy[i] = int(std::lround(gfy[i]));
        }
    } else {
        matchGrid(pc, pp, G, range, gw, gh, gx, gy);
    }

    Integral ii;
    ii.build(pc[0]);
    for (int ty = 0; ty < cur.h; ty += 64)
        for (int tx = 0; tx < cur.w; tx += 64)
            partition(tx, ty, 64, base, variety, s.seed, ii, cur.w, cur.h, mf.blocks);

    mf.cell = 4;
    mf.base = base;
    mf.cw = (cur.w + 3) / 4;
    mf.ch = (cur.h + 3) / 4;
    mf.dx.assign(size_t(mf.cw) * mf.ch, 0.f);
    mf.dy.assign(size_t(mf.cw) * mf.ch, 0.f);

    const Plane& C = pc[0];
    const Plane& P = pp[0];
    parallelFor(int(mf.blocks.size()), [&](int bi) {
        const Block& b = mf.blocks[bi];
        const int x0 = b.x, y0 = b.y;
        const int x1 = std::min(x0 + b.size, C.w), y1 = std::min(y0 + b.size, C.h);
        const float lambda = 0.004f * b.size * b.size;
        // What this block is expected to do: nothing (raw), or what the guide
        // under its middle does (codec), so undecided blocks go with the flow.
        int ex = 0, ey = 0;
        float efx = 0.f, efy = 0.f;  // (the same, to the quarter pixel)
        if (s.codec) {
            const int gcx = std::min((x0 + x1) / 2 / G, gw - 1), gcy = std::min((y0 + y1) / 2 / G, gh - 1);
            ex = gx[size_t(gcy) * gw + gcx];
            ey = gy[size_t(gcy) * gw + gcx];
            efx = gfx[size_t(gcy) * gw + gcx];
            efy = gfy[size_t(gcy) * gw + gcx];
        }
        auto pen = [&](int ux, int uy) { return lambda * float(std::abs(ux - ex) + std::abs(uy - ey)); };
        // Candidates: the expected vector, plus guide vectors under and around the block.
        int cand[41][2];
        int nc = 0;
        cand[nc][0] = ex; cand[nc][1] = ey; ++nc;
        int gx0 = std::max(0, x0 / G - 1), gx1 = std::min(gw - 1, (x1 - 1) / G + 1);
        int gy0 = std::max(0, y0 / G - 1), gy1 = std::min(gh - 1, (y1 - 1) / G + 1);
        for (int y = gy0; y <= gy1 && nc < 40; ++y)
            for (int x = gx0; x <= gx1 && nc < 40; ++x) {
                int vx = gx[y * gw + x], vy = gy[y * gw + x];
                bool dup = false;
                for (int i = 0; i < nc && !dup; ++i) dup = cand[i][0] == vx && cand[i][1] == vy;
                if (!dup) { cand[nc][0] = vx; cand[nc][1] = vy; ++nc; }
            }
        if (s.codec && (ex || ey)) { cand[nc][0] = 0; cand[nc][1] = 0; ++nc; }
        Pick best{ex, ey, std::numeric_limits<float>::max(), 0.f, false};
        for (int i = 0; i < nc; ++i)
            tryVector(C, P, x0, y0, x1, y1, cand[i][0], cand[i][1], pen(cand[i][0], cand[i][1]), best);
        // Small diamond refinement.
        for (int it = 0; it < 4; ++it) {
            static const int d4[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            bool moved = false;
            for (auto& d : d4) {
                int ux = best.x + d[0], uy = best.y + d[1];
                if (std::abs(ux) > range || std::abs(uy) > range) continue;
                const float before = best.cost;
                tryVector(C, P, x0, y0, x1, y1, ux, uy, pen(ux, uy), best);
                if (best.cost < before) moved = true;
            }
            if (!moved) break;
        }
        float fx = float(best.x), fy = float(best.y);
        if (s.codec) {
            const float here = refineSubPixel(C, P, x0, y0, x1, y1, fx, fy, best.whole ? &best.sad : nullptr);
            // A block that can't tell the difference takes the guide's fraction too.
            if ((fx != efx || fy != efy) && std::fabs(fx - efx) <= 1.f && std::fabs(fy - efy) <= 1.f) {
                const float stay = here + 3.f * lambda * (std::fabs(fx - efx) + std::fabs(fy - efy));
                if (blockSADf(C, P, x0, y0, x1, y1, efx, efy, stay) < stay) {
                    fx = efx;
                    fy = efy;
                }
            }
        }
        for (int cy = y0 / 4; cy < (y1 + 3) / 4; ++cy)
            for (int cx = x0 / 4; cx < (x1 + 3) / 4; ++cx) {
                mf.dx[size_t(cy) * mf.cw + cx] = fx;
                mf.dy[size_t(cy) * mf.cw + cx] = fy;
            }
    });
    return mf;
}

MotionField estimateMotion(const ImageRef& cur, const ImageRef& prev, const MotionSettings& s) {
    if (cur.empty() || prev.empty() || prev.w != cur.w || prev.h != cur.h) return MotionField();
    const int block = std::max(4, s.block);
    if (s.coarse && block >= 8 && cur.w % 2 == 0 && cur.h % 2 == 0 && cur.w >= 128 && cur.h >= 128) {
        // A big picture: find the motion on a half-size copy, with blocks and
        // reach halved to match, then scale the answer back up. The same
        // blocks on the picture, vectors to the half pixel instead of the
        // quarter, for about a quarter of the work.
        MotionSettings h = s;
        h.coarse = false;
        h.block = block / 2;
        h.range = std::max(1, (s.range + 1) / 2);
        MotionField mf = estimateOnLuma(lumaHalf(cur), lumaHalf(prev), h);
        mf.w = cur.w;
        mf.h = cur.h;
        mf.cell *= 2;
        mf.base *= 2;
        for (float& v : mf.dx) v *= 2.f;
        for (float& v : mf.dy) v *= 2.f;
        for (Block& b : mf.blocks) {
            b.x *= 2;
            b.y *= 2;
            b.size *= 2;
        }
        return mf;
    }
    return estimateOnLuma(lumaOf(cur), lumaOf(prev), s);
}

size_t PackedField::bytes() const {
    return (bx.capacity() + by.capacity()) * sizeof(uint16_t) + bsize.capacity() +
           (qx.capacity() + qy.capacity()) * sizeof(int16_t) +
           (whole.dx.capacity() + whole.dy.capacity()) * sizeof(float) + whole.blocks.capacity() * sizeof(Block);
}

MotionField unpack(const PackedField& p) {
    if (!p.packed) return p.whole;
    MotionField mf;
    mf.cell = p.cell;
    mf.base = p.base;
    mf.cw = p.cw;
    mf.ch = p.ch;
    mf.w = p.w;
    mf.h = p.h;
    mf.sharp = p.sharp;
    const size_t cells = size_t(p.cw) * p.ch, nb = p.qx.size();
    mf.dx.assign(cells, 0.f);
    mf.dy.assign(cells, 0.f);
    mf.blocks.reserve(nb);
    if (p.grid) {
        for (size_t i = 0; i < nb; ++i) {
            mf.dx[i] = float(p.qx[i]) * 0.25f;
            mf.dy[i] = float(p.qy[i]) * 0.25f;
            mf.blocks.push_back(Block{int(i % size_t(p.cw)) * p.cell, int(i / size_t(p.cw)) * p.cell, p.cell});
        }
        return mf;
    }
    for (size_t i = 0; i < nb; ++i) {
        const Block b{int(p.bx[i]), int(p.by[i]), int(p.bsize[i])};
        mf.blocks.push_back(b);
        // The cells the block covers (as estimateMotion fills them in).
        const float vx = float(p.qx[i]) * 0.25f, vy = float(p.qy[i]) * 0.25f;
        const int x1 = std::min(b.x + b.size, p.w), y1 = std::min(b.y + b.size, p.h);
        const int cx1 = std::min(p.cw, (x1 + p.cell - 1) / p.cell), cy1 = std::min(p.ch, (y1 + p.cell - 1) / p.cell);
        for (int cy = b.y / p.cell; cy < cy1; ++cy)
            for (int cx = b.x / p.cell; cx < cx1; ++cx) {
                mf.dx[size_t(cy) * p.cw + cx] = vx;
                mf.dy[size_t(cy) * p.cw + cx] = vy;
            }
    }
    return mf;
}

PackedField pack(const MotionField& mf) {
    PackedField p;
    p.cell = mf.cell;
    p.base = mf.base;
    p.cw = mf.cw;
    p.ch = mf.ch;
    p.w = mf.w;
    p.h = mf.h;
    p.sharp = mf.sharp;
    const size_t cells = size_t(mf.cw) * mf.ch, nb = mf.blocks.size();
    bool ok = !mf.empty() && mf.cell > 0 && mf.dx.size() == cells && mf.dy.size() == cells && nb > 0;
    if (ok) {
        p.grid = nb == cells;
        for (size_t i = 0; i < nb && p.grid; ++i) {
            const Block& b = mf.blocks[i];
            p.grid = b.x == int(i % size_t(mf.cw)) * mf.cell && b.y == int(i / size_t(mf.cw)) * mf.cell && b.size == mf.cell;
        }
        p.qx.resize(nb);
        p.qy.resize(nb);
        if (!p.grid) {
            p.bx.resize(nb);
            p.by.resize(nb);
            p.bsize.resize(nb);
        }
        for (size_t i = 0; i < nb && ok; ++i) {
            const Block& b = mf.blocks[i];
            size_t c = i;
            if (!p.grid) {
                ok = b.x >= 0 && b.y >= 0 && b.x <= 0xffff && b.y <= 0xffff && b.size > 0 && b.size <= 0xff &&
                     b.x / mf.cell < mf.cw && b.y / mf.cell < mf.ch;
                if (!ok) break;
                p.bx[i] = uint16_t(b.x);
                p.by[i] = uint16_t(b.y);
                p.bsize[i] = uint8_t(b.size);
                c = size_t(b.y / mf.cell) * mf.cw + size_t(b.x / mf.cell);
            }
            const float qx = mf.dx[c] * 4.f, qy = mf.dy[c] * 4.f;
            ok = std::fabs(qx) <= 32000.f && std::fabs(qy) <= 32000.f;  // (false for a NaN, too)
            if (ok) {
                p.qx[i] = int16_t(std::lround(qx));
                p.qy[i] = int16_t(std::lround(qy));
            }
        }
    }
    if (ok) {
        // Only if unpacking gives back the very same field, bit for bit.
        p.packed = true;
        const MotionField back = unpack(p);
        ok = back.cell == mf.cell && back.base == mf.base && back.cw == mf.cw && back.ch == mf.ch &&
             back.w == mf.w && back.h == mf.h && back.sharp == mf.sharp && back.blocks.size() == nb &&
             std::memcmp(back.dx.data(), mf.dx.data(), cells * sizeof(float)) == 0 &&
             std::memcmp(back.dy.data(), mf.dy.data(), cells * sizeof(float)) == 0;
        for (size_t i = 0; i < nb && ok; ++i)
            ok = back.blocks[i].x == mf.blocks[i].x && back.blocks[i].y == mf.blocks[i].y &&
                 back.blocks[i].size == mf.blocks[i].size;
    }
    p.packed = ok;
    if (!ok) {
        p = PackedField();
        p.whole = mf;
    }
    return p;
}

namespace {

inline void sampleBilinear(const ImageRef& img, float fx, float fy, float* out) {
    fx = std::min(std::max(fx, 0.f), float(img.w - 1));
    fy = std::min(std::max(fy, 0.f), float(img.h - 1));
    int x0 = int(fx), y0 = int(fy);
    int x1 = std::min(x0 + 1, img.w - 1), y1 = std::min(y0 + 1, img.h - 1);
    float tx = fx - x0, ty = fy - y0;
    const float* a = img.row(y0) + x0 * 4;
    const float* b = img.row(y0) + x1 * 4;
    const float* c = img.row(y1) + x0 * 4;
    const float* d = img.row(y1) + x1 * 4;
    for (int k = 0; k < 4; ++k) {
        float top = a[k] + (b[k] - a[k]) * tx;
        float bot = c[k] + (d[k] - c[k]) * tx;
        out[k] = top + (bot - top) * ty;
    }
}

// The same, with a sharp (Catmull-Rom) filter, as an encoder's sub-pixel
// filters are: a picture moved a fraction of a pixel every frame for a
// hundred frames stays crisp instead of going soft. Limited to the range of
// the four pixels around the point, so it can't ring. A whole-pixel move is
// an exact copy.
//
// In two parts. Where the point falls and how its sixteen neighbours are
// weighted depends only on the point and the picture's size, so when two
// pictures are moved by the same vector (the state, and the real frame the
// residual is measured from) that part is worked out once for both.
struct SharpTaps {
    bool whole;  // a whole-pixel move: copy pixel (xs[1], ys[1])
    int xs[4], ys[4];
    float wx[4], wy[4];
};

inline SharpTaps sharpTaps(int w, int h, float fx, float fy) {
    SharpTaps t;
    fx = std::min(std::max(fx, 0.f), float(w - 1));
    fy = std::min(std::max(fy, 0.f), float(h - 1));
    const int x1 = int(fx), y1 = int(fy);
    const float tx = fx - x1, ty = fy - y1;
    t.whole = tx == 0.f && ty == 0.f;
    if (t.whole) {
        t.xs[1] = x1;
        t.ys[1] = y1;
        return t;
    }
    auto weights = [](float t, float* w) {
        const float t2 = t * t, t3 = t2 * t;
        w[0] = -0.5f * t3 + t2 - 0.5f * t;
        w[1] = 1.5f * t3 - 2.5f * t2 + 1.f;
        w[2] = -1.5f * t3 + 2.f * t2 + 0.5f * t;
        w[3] = 0.5f * t3 - 0.5f * t2;
    };
    weights(tx, t.wx);
    weights(ty, t.wy);
    for (int k = 0; k < 4; ++k) {
        t.xs[k] = std::min(std::max(x1 - 1 + k, 0), w - 1);
        t.ys[k] = std::min(std::max(y1 - 1 + k, 0), h - 1);
    }
    return t;
}

inline void sampleSharp(const ImageRef& img, const SharpTaps& t, float* out) {
    if (t.whole) {
        std::memcpy(out, img.row(t.ys[1]) + size_t(t.xs[1]) * 4, 4 * sizeof(float));
        return;
    }
    const int* xs = t.xs;
    const int* ys = t.ys;
    float acc[4] = {0, 0, 0, 0};
    for (int j = 0; j < 4; ++j) {
        const float* row = img.row(ys[j]);
        for (int i = 0; i < 4; ++i) {
            const float w = t.wx[i] * t.wy[j];
            const float* p = row + size_t(xs[i]) * 4;
            for (int k = 0; k < 4; ++k) acc[k] += w * p[k];
        }
    }
    const float* a = img.row(ys[1]) + size_t(xs[1]) * 4;
    const float* b = img.row(ys[1]) + size_t(xs[2]) * 4;
    const float* c = img.row(ys[2]) + size_t(xs[1]) * 4;
    const float* d = img.row(ys[2]) + size_t(xs[2]) * 4;
    for (int k = 0; k < 4; ++k) {
        const float lo = std::min(std::min(a[k], b[k]), std::min(c[k], d[k]));
        const float hi = std::max(std::max(a[k], b[k]), std::max(c[k], d[k]));
        out[k] = std::min(std::max(acc[k], lo), hi);
    }
}

// Box-blur a per-cell field so vectors can be interpolated smoothly.
std::vector<float> blurCells(const std::vector<float>& f, int cw, int ch, int r) {
    if (r <= 0) return f;
    std::vector<float> tmp(f.size()), out(f.size());
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
            float s = 0; int n = 0;
            for (int i = std::max(0, x - r); i <= std::min(cw - 1, x + r); ++i, ++n) s += f[size_t(y) * cw + i];
            tmp[size_t(y) * cw + x] = s / n;
        }
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
            float s = 0; int n = 0;
            for (int j = std::max(0, y - r); j <= std::min(ch - 1, y + r); ++j, ++n) s += tmp[size_t(j) * cw + x];
            out[size_t(y) * cw + x] = s / n;
        }
    return out;
}

// Per-cell behaviour for one step.
enum CellMode : uint8_t { kNormal = 0, kStuck = 1, kStreak = 2 };

struct Plan {
    MotionField mf;              // vectors after scatter
    std::vector<uint8_t> mode;   // per cell
    std::vector<float> anchor;   // streak source row, per cell
    int ecw = 0, ech = 0;             // colour error grid (4 px cells)
    std::vector<float> dY, dCb, dCr;  // colour error per 4 px cell (empty if none)
    std::vector<int> flatten;    // indices into mf.blocks
};

// One row of out(p) = ref(p + scale * v(p)), for `n` pictures of one size
// moved by the same vectors: refs[m] into outs[m] (ref.w pixels each).
void predictRow(const ImageRef* refs, int n, const Plan& pl, const std::vector<float>* sdx,
                const std::vector<float>* sdy, float scale, int y, float* const* outs) {
    const MotionField& mf = pl.mf;
    const ImageRef& ref = refs[0];
    if (mf.empty() || mf.w != ref.w || mf.h != ref.h) {
        for (int m = 0; m < n; ++m) std::memcpy(outs[m], refs[m].row(y), size_t(ref.w) * 4 * sizeof(float));
        return;
    }
    const bool smooth = sdx && sdy;
    const int cy = std::min(y / mf.cell, mf.ch - 1);
    // cx = min(x / cell, cw - 1), counted along the row (dividing for every
    // pixel costs as much as the pixel does, where the picture isn't moving).
    int cx = 0, cellEnd = mf.cell;
    for (int x = 0; x < ref.w; ++x) {
        if (x == cellEnd && cx < mf.cw - 1) {
            ++cx;
            cellEnd += mf.cell;
        }
        const size_t c = size_t(cy) * mf.cw + cx;
        const size_t at = size_t(x) * 4;
        const uint8_t mode = pl.mode.empty() ? uint8_t(kNormal) : pl.mode[c];
        if (mode == kStuck) {
            for (int m = 0; m < n; ++m) std::memcpy(outs[m] + at, refs[m].row(y) + at, 4 * sizeof(float));
            continue;
        }
        if (mode == kStreak) {
            for (int m = 0; m < n; ++m) sampleBilinear(refs[m], float(x), pl.anchor[c], outs[m] + at);
            continue;
        }
        float vx, vy;
        if (smooth) {
            float gx = (x + 0.5f) / mf.cell - 0.5f, gy = (y + 0.5f) / mf.cell - 0.5f;
            gx = std::min(std::max(gx, 0.f), float(mf.cw - 1));
            gy = std::min(std::max(gy, 0.f), float(mf.ch - 1));
            int x0 = int(gx), y0 = int(gy);
            int x1 = std::min(x0 + 1, mf.cw - 1), y1 = std::min(y0 + 1, mf.ch - 1);
            float tx = gx - x0, ty = gy - y0;
            auto lerp2 = [&](const std::vector<float>& f) {
                float a = f[size_t(y0) * mf.cw + x0], b = f[size_t(y0) * mf.cw + x1];
                float cc = f[size_t(y1) * mf.cw + x0], dd = f[size_t(y1) * mf.cw + x1];
                float top = a + (b - a) * tx, bot = cc + (dd - cc) * tx;
                return top + (bot - top) * ty;
            };
            vx = lerp2(*sdx);
            vy = lerp2(*sdy);
        } else {
            vx = mf.dx[c];
            vy = mf.dy[c];
        }
        if (mf.sharp) {
            const SharpTaps taps = sharpTaps(ref.w, ref.h, x + vx * scale, y + vy * scale);
            for (int m = 0; m < n; ++m) sampleSharp(refs[m], taps, outs[m] + at);
        } else {
            for (int m = 0; m < n; ++m) sampleBilinear(refs[m], x + vx * scale, y + vy * scale, outs[m] + at);
        }
    }
}

void predictPlan(const ImageRef& ref, const Plan& pl, const std::vector<float>* sdx,
                 const std::vector<float>* sdy, float scale, Image& out) {
    if (out.w != ref.w || out.h != ref.h) out = Image(ref.w, ref.h);
    parallelFor((ref.h + kBand - 1) / kBand, [&](int b) {
        for (int y = b * kBand, ye = std::min(ref.h, y + kBand); y < ye; ++y) {
            float* const o = out.row(y);
            predictRow(&ref, 1, pl, sdx, sdy, scale, y, &o);
        }
    });
}

// Glitch rolls are keyed by block position and a time bucket, so a glitch
// lasts `hold` frames and doesn't flicker; each block's bucket is offset so
// they don't all change on the same frame.
inline bool roll(uint32_t seed, const Block& b, int k, int hold, uint64_t kind, float chance,
                 uint64_t* bucketOut = nullptr) {
    if (chance <= 0.f) return false;
    hold = std::max(1, hold);
    uint64_t phase = hashN(seed, 0x9A5E, uint64_t(b.x), uint64_t(b.y)) % uint64_t(hold);
    uint64_t bucket = (uint64_t(int64_t(k) + (int64_t(1) << 40)) + phase) / uint64_t(hold);
    if (bucketOut) *bucketOut = bucket;
    return rnd(seed, kind, uint64_t(b.x) | (uint64_t(b.y) << 20) | (uint64_t(b.size) << 40), bucket) <
           chance;
}

Plan makePlan(const MotionField& src, const StepSettings& s, int k, int imgH) {
    Plan pl;
    pl.mf = src;
    const GlitchSettings& g = s.glitch;
    const bool anyBlock = g.stuck > 0 || g.scatter > 0 || g.streak > 0 || g.flatten > 0;
    const bool anyColour = g.colourErr > 0;
    if (!anyBlock && !anyColour) return pl;

    const size_t nc = size_t(src.cw) * src.ch;
    pl.mode.assign(nc, kNormal);
    pl.anchor.assign(nc, 0.f);
    if (anyColour) {
        pl.ecw = (src.w + 3) / 4;
        pl.ech = (imgH + 3) / 4;
        const size_t ne = size_t(pl.ecw) * pl.ech;
        pl.dY.assign(ne, 0.f);
        pl.dCb.assign(ne, 0.f);
        pl.dCr.assign(ne, 0.f);
    }
    const uint32_t seed = s.seed;
    for (size_t bi = 0; bi < src.blocks.size(); ++bi) {
        const Block& b = src.blocks[bi];
        const int cx0 = b.x / src.cell, cy0 = b.y / src.cell;
        const int cx1 = std::min(src.cw, (b.x + b.size + src.cell - 1) / src.cell);
        const int cy1 = std::min(src.ch, (b.y + b.size + src.cell - 1) / src.cell);
        auto forCells = [&](auto fn) {
            for (int cy = cy0; cy < cy1; ++cy)
                for (int cx = cx0; cx < cx1; ++cx) fn(size_t(cy) * src.cw + cx);
        };
        uint64_t bucket = 0;
        if (roll(seed, b, k, g.hold, 1, g.stuck)) {
            forCells([&](size_t c) { pl.mode[c] = kStuck; });
        } else if (roll(seed, b, k, g.hold, 2, g.streak)) {
            // Visual top row of the block; everything below copies it.
            float top = g.upSign > 0 ? float(std::min(b.y + b.size, imgH) - 1) : float(b.y);
            forCells([&](size_t c) { pl.mode[c] = kStreak; pl.anchor[c] = top; });
        } else if (roll(seed, b, k, g.hold, 3, g.scatter, &bucket)) {
            float r = float(std::max(8, s.range * 2));
            float vx = (rnd(seed, 30, uint64_t(b.x), uint64_t(b.y), bucket) * 2.f - 1.f) * r;
            float vy = (rnd(seed, 31, uint64_t(b.x), uint64_t(b.y), bucket) * 2.f - 1.f) * r;
            forCells([&](size_t c) { pl.mf.dx[c] = vx; pl.mf.dy[c] = vy; });
        }
        if (roll(seed, b, k, g.hold, 4, g.flatten)) pl.flatten.push_back(int(bi));
    }
    if (anyColour) {
        // Colour (DC) errors: a soft blotch of wrong colour lands on a single
        // frame; after that the motion carries it along, like a decoder
        // propagating a damaged block. Rare per macroblock, sized 1-3 blocks.
        const int E = std::max(16, src.base);
        const float st = g.colourErrStrength * 0.35f;
        const float chance = std::min(1.f, g.colourErr) * 0.012f;
        const uint64_t kk = uint64_t(int64_t(k) + (int64_t(1) << 40));
        for (int ey = 0; ey < imgH; ey += E)
            for (int ex = 0; ex < src.w; ex += E) {
                const uint64_t key = (uint64_t(ex) << 20) ^ uint64_t(ey);
                if (rnd(seed, 50, key, kk) >= chance) continue;
                const float R = E * (0.6f + 1.2f * rnd(seed, 54, key, kk));
                const float cxp = ex + E * rnd(seed, 55, key, kk), cyp = ey + E * rnd(seed, 56, key, kk);
                const float ang = 6.2831853f * rnd(seed, 51, key, kk);
                const float mag = st * (0.5f + 0.5f * rnd(seed, 52, key, kk));
                const float db = std::cos(ang) * mag, dr = std::sin(ang) * mag;
                const float dy = (rnd(seed, 53, key, kk) * 2.f - 1.f) * st * 0.3f;
                const int gx0 = std::max(0, int((cxp - R) / 4)), gx1 = std::min(pl.ecw - 1, int((cxp + R) / 4));
                const int gy0 = std::max(0, int((cyp - R) / 4)), gy1 = std::min(pl.ech - 1, int((cyp + R) / 4));
                for (int gy = gy0; gy <= gy1; ++gy)
                    for (int gx = gx0; gx <= gx1; ++gx) {
                        float d = std::hypot(gx * 4 + 2 - cxp, gy * 4 + 2 - cyp) / R;
                        if (d >= 1.f) continue;
                        float wgt = (1.f - d * d) * (1.f - d * d);
                        size_t c = size_t(gy) * pl.ecw + gx;
                        pl.dY[c] += dy * wgt; pl.dCb[c] += db * wgt; pl.dCr[c] += dr * wgt;
                    }
            }
    }
    return pl;
}

// The brightest value in the picture (at least 1). Worked out a band of rows
// at a time: the largest of the bands' largest is the largest of all.
float maxValue(const ImageRef& img) {
    const int bands = (img.h + kBand - 1) / kBand;
    std::vector<float> most(size_t(std::max(bands, 0)), 1.f);
    parallelFor(bands, [&](int b) {
        float m = 1.f;
        for (int y = b * kBand, ye = std::min(img.h, y + kBand); y < ye; ++y) {
            const float* p = img.row(y);
            for (int x = 0; x < img.w; ++x, p += 4) m = std::max(m, std::max(p[0], std::max(p[1], p[2])));
        }
        most[size_t(b)] = m;
    });
    float m = 1.f;
    for (float v : most) m = std::max(m, v);
    return m;
}

// Rec.709 Y'CbCr.
inline void toYCC(const float* p, float& y, float& cb, float& cr) {
    y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
    cb = (p[2] - y) / 1.8556f;
    cr = (p[0] - y) / 1.5748f;
}
inline void fromYCC(float y, float cb, float cr, float* p) {
    float r = y + 1.5748f * cr;
    float b = y + 1.8556f * cb;
    p[0] = r;
    p[2] = b;
    p[1] = (y - 0.2126f * r - 0.0722f * b) / 0.7152f;
}

}  // namespace

void predict(const ImageRef& ref, const MotionField& mf, float scale, bool smooth, Image& out) {
    Plan pl;
    pl.mf = mf;
    std::vector<float> sdx, sdy;
    if (smooth && !mf.empty()) {
        int r = std::max(0, mf.base / mf.cell / 2);
        sdx = blurCells(mf.dx, mf.cw, mf.ch, r);
        sdy = blurCells(mf.dy, mf.cw, mf.ch, r);
    }
    predictPlan(ref, pl, smooth ? &sdx : nullptr, smooth ? &sdy : nullptr, scale, out);
}

std::vector<StepSpec> schedule(int start, int t, const TimeSettings& ts) {
    std::vector<StepSpec> out;
    if (t <= start) return out;
    out.reserve(size_t(t - start));
    enum { kRun, kRepeat, kFreeze, kReverse };
    int p = start, remaining = 0, mode = kRun;
    const float ch[5] = {std::max(0.f, ts.repeat), std::max(0.f, ts.freeze),
                         std::max(0.f, ts.jumpBack), std::max(0.f, ts.jumpFwd),
                         std::max(0.f, ts.reverse)};
    const float sum = ch[0] + ch[1] + ch[2] + ch[3] + ch[4];
    const float norm = sum > 1.f ? 1.f / sum : 1.f;
    const int maxLen = std::max(1, ts.maxLen), maxJump = std::max(1, ts.maxJump);

    for (int k = start + 1; k <= t; ++k) {
        if (remaining <= 0) {
            mode = kRun;
            const bool allowed = ts.every <= 0 || ((k - start) % ts.every) == 0;
            if (allowed && sum > 0.f) {
                float r = rnd(ts.seed, 0x71AE, uint64_t(k));
                int ev = -1;
                float acc = 0.f;
                for (int i = 0; i < 5; ++i) {
                    acc += ch[i] * norm;
                    if (r < acc) { ev = i; break; }
                }
                int len = 1 + std::min(maxLen - 1, int(rnd(ts.seed, 0x71AF, uint64_t(k)) * maxLen));
                int dist = 1 + std::min(maxJump - 1, int(rnd(ts.seed, 0x71B0, uint64_t(k)) * maxJump));
                if (ev == 0) { mode = kRepeat; remaining = len; }
                else if (ev == 1) { mode = kFreeze; remaining = len; }
                else if (ev == 2) { p = std::max(start, p - dist); }
                else if (ev == 3) {
                    // Lurch: one step carrying the motion of the whole jump.
                    out.push_back(StepSpec{true, p + dist, p});
                    p += dist;
                    continue;
                } else if (ev == 4) { mode = kReverse; remaining = len; }
            }
        }
        StepSpec s;
        switch (mode) {
            case kRepeat: {
                int a = std::max(p, start + 1);
                s = StepSpec{true, a, a - 1};
                break;
            }
            case kFreeze:
                s = StepSpec{false, 0, 0};
                break;
            case kReverse:
                if (p - 1 >= start) {
                    s = StepSpec{true, p - 1, p};
                    --p;
                    break;
                }
                mode = kRun;
                remaining = 0;
                [[fallthrough]];
            default:
                s = StepSpec{true, p + 1, p};
                ++p;
        }
        out.push_back(s);
        --remaining;
    }
    return out;
}

void stepInto(const ImageRef& old, Image& next, const ImageRef& resCur, const ImageRef& resPrev,
              const ImageRef& healTo, const MotionField& mfIn, const StepSettings& s, int k) {
    if (old.empty()) return;
    Plan pl = makePlan(mfIn, s, k, old.h);

    std::vector<float> sdx, sdy;
    if (s.smooth && !pl.mf.empty()) {
        int r = std::max(0, pl.mf.base / pl.mf.cell / 2);
        sdx = blurCells(pl.mf.dx, pl.mf.cw, pl.mf.ch, r);
        sdy = blurCells(pl.mf.dy, pl.mf.cw, pl.mf.ch, r);
    }
    const std::vector<float>* px = s.smooth ? &sdx : nullptr;
    const std::vector<float>* py = s.smooth ? &sdy : nullptr;

    const ColourSettings& col = s.colour;
    const bool drift = col.chromaDrift > 0.f;
    const float driftScale = s.motionScale * (1.f + 2.f * col.chromaDrift);
    const bool useRes = s.residual > 0.f && !resCur.empty() && !resPrev.empty() && resCur.w == old.w &&
                        resCur.h == old.h && resPrev.w == old.w && resPrev.h == old.h;
    const bool heal = s.heal > 0.f && !healTo.empty() && healTo.w == old.w && healTo.h == old.h;
    const float hi = maxValue(useRes ? resCur : (heal ? healTo : old));

    const float chromaGain = 1.f + 1.5f * col.bleed;
    const float sat = 1.f + 0.025f * col.satBuild;
    const float ang = col.hueDrift * 3.14159265f / 180.f;
    const float ca = std::cos(ang) * sat, sa = std::sin(ang) * sat;
    const bool rotate = col.hueDrift != 0.f || col.satBuild != 0.f;
    const bool errs = !pl.dY.empty();
    const bool plainRGB = !drift && !rotate && !errs && col.bleed == 0.f;
    const MotionField& mf = pl.mf;

    // The new picture is built in the spare frame, a row at a time: the moved
    // state goes straight into its row, and the other moved pictures a row
    // needs (the colour moved further, the real frame before) only ever exist
    // as one row each. Nothing else the size of a frame is needed.
    if (next.w != old.w || next.h != old.h || next.px.size() != size_t(old.w) * size_t(old.h) * 4)
        next = Image(old.w, old.h);
    const size_t rowFloats = size_t(old.w) * 4;
    const ImageRef moved[2] = {old, resPrev};  // (moved by the same vectors)
    parallelFor((old.h + kBand - 1) / kBand, [&](int band) {
        std::vector<float> driftRow(drift ? rowFloats : 0), realRow(useRes ? rowFloats : 0);
        for (int y = band * kBand, ye = std::min(old.h, y + kBand); y < ye; ++y) {
            float* o = next.row(y);
            float* const rows[2] = {o, realRow.data()};
            float* const driftRows[1] = {driftRow.data()};
            predictRow(moved, useRes ? 2 : 1, pl, px, py, s.motionScale, y, rows);
            if (drift) predictRow(&old, 1, pl, px, py, driftScale, y, driftRows);
            const float* ps = o;  // (each pixel is read before it is written over)
            const float* pd = drift ? driftRow.data() : nullptr;
            const float* pr = useRes ? realRow.data() : nullptr;
            const float* rc = useRes ? resCur.row(y) : nullptr;
            const float* hc = heal ? healTo.row(y) : nullptr;
            const int cy = std::min(y / mf.cell, std::max(0, mf.ch - 1));
            int cx = 0, cellEnd = mf.cell;  // cx = min(x / cell, cw - 1), counted along
            for (int x = 0; x < old.w; ++x) {
                if (x == cellEnd && cx < mf.cw - 1) {
                    ++cx;
                    cellEnd += mf.cell;
                }
                const size_t i = size_t(x) * 4;
                const size_t c = mf.empty() ? 0 : size_t(cy) * mf.cw + cx;
                const bool stuck = !pl.mode.empty() && pl.mode[c] == kStuck;
                if (plainRGB) {
                    // No colour controls: same maths in RGB, much cheaper.
                    const float a = rc ? rc[i + 3] : ps[i + 3];
                    for (int ch = 0; ch < 3; ++ch) {
                        float v = ps[i + ch];
                        if (pr && !stuck) v += s.residual * (rc[i + ch] - pr[i + ch]);
                        if (hc) v += (hc[i + ch] - v) * s.heal;
                        o[i + ch] = std::min(std::max(v, 0.f), hi);
                    }
                    o[i + 3] = a;
                    continue;
                }
                const float a = rc ? rc[i + 3] : ps[i + 3];
                float Y, Cb, Cr;
                toYCC(ps + i, Y, Cb, Cr);
                if (pd) { float y2; toYCC(pd + i, y2, Cb, Cr); }
                if (pr && !stuck) {
                    float y1, b1, r1, y0, b0, r0;
                    toYCC(rc + i, y1, b1, r1);
                    toYCC(pr + i, y0, b0, r0);
                    Y += s.residual * (y1 - y0);
                    Cb += s.residual * chromaGain * (b1 - b0);
                    Cr += s.residual * chromaGain * (r1 - r0);
                }
                if (rotate) {
                    float nb = Cb * ca - Cr * sa, nr = Cb * sa + Cr * ca;
                    Cb = nb; Cr = nr;
                }
                if (errs) {
                    const size_t e = size_t(std::min(y / 4, pl.ech - 1)) * pl.ecw + std::min(x / 4, pl.ecw - 1);
                    Y += pl.dY[e]; Cb += pl.dCb[e]; Cr += pl.dCr[e];
                }
                float rgb[3];
                fromYCC(Y, Cb, Cr, rgb);
                for (int ch = 0; ch < 3; ++ch) {
                    float v = rgb[ch];
                    if (hc) v += (hc[i + ch] - v) * s.heal;
                    o[i + ch] = std::min(std::max(v, 0.f), hi);
                }
                o[i + 3] = a;
            }
        }
    });

    // Flattened blocks: one flat colour each (a block that lost its AC data).
    parallelFor(int(pl.flatten.size()), [&](int fi) {
        const Block& b = mf.blocks[pl.flatten[fi]];
        const int x1 = std::min(b.x + b.size, next.w), y1 = std::min(b.y + b.size, next.h);
        double sum[3] = {0, 0, 0};
        int n = 0;
        for (int y = b.y; y < y1; ++y)
            for (int x = b.x; x < x1; ++x, ++n) {
                const float* p = next.row(y) + size_t(x) * 4;
                sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2];
            }
        if (!n) return;
        for (int y = b.y; y < y1; ++y)
            for (int x = b.x; x < x1; ++x) {
                float* p = next.row(y) + size_t(x) * 4;
                p[0] = float(sum[0] / n); p[1] = float(sum[1] / n); p[2] = float(sum[2] / n);
            }
    });

}

void step(Image& state, const ImageRef& resCur, const ImageRef& resPrev, const ImageRef& healTo,
          const MotionField& mf, const StepSettings& s, int k, Scratch& sc) {
    if (state.empty()) return;
    stepInto(state, sc.next, resCur, resPrev, healTo, mf, s, k);
    // The picture just built is the state now; the old one is the spare.
    state.px.swap(sc.next.px);
}

uint64_t fingerprint(const ImageRef& img) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint32_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(uint32_t(img.w));
    mix(uint32_t(img.h));
    if (img.empty()) return h;
    for (int j = 0; j < 24; ++j) {
        int y = int((j + 0.5f) * img.h / 24);
        for (int i = 0; i < 40; ++i) {
            int x = int((i + 0.5f) * img.w / 40);
            const float* p = img.row(y) + x * 4;
            for (int k = 0; k < 4; ++k) {
                uint32_t bits;
                std::memcpy(&bits, p + k, 4);
                mix(bits);
            }
        }
    }
    return h;
}

}  // namespace mosh
