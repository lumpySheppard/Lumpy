// motion_check: the "Codec" motion is sub-pixel and coherent.
//
// A picture slides 2.5 pixels a frame. Part of it is textured, part is flat
// (a wall, the sky). An encoder gives every block the same vector, the flat
// ones included: they can't tell where they went, so they go with their
// neighbours, and the picture moves as one. Whole-pixel, every-block-for-
// itself matching (Raw Blocks) can only say 2 or 3, and leaves flat blocks
// where they are, which is what tears the picture apart.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "MoshEngine.h"

using namespace mosh;

namespace {
const int W = 320, H = 192;
const float kShift = 2.5f;

float smooth(float a, float b, float x) {
    const float t = std::min(1.f, std::max(0.f, (x - a) / (b - a)));
    return t * t * (3.f - 2.f * t);
}

float pattern(float x, float y) {
    const float tex = 0.5f + 0.2f * std::sin(x * 0.21f) * std::cos(y * 0.17f) +
                      0.15f * std::sin(x * 0.047f + y * 0.09f) +
                      0.1f * std::sin(x * 0.63f + 1.f) * std::sin(y * 0.55f);
    // A flat patch, 130 pixels across, running off the bottom of the frame.
    const float flat = smooth(96.f, 104.f, y) * smooth(120.f, 128.f, x) * (1.f - smooth(252.f, 260.f, x));
    return tex + (0.5f - tex) * flat;
}

Image frame(float shift) {
    Image im(W, H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            float* p = im.row(y) + size_t(x) * 4;
            p[0] = p[1] = p[2] = pattern(x - shift, float(y));
            p[3] = 1.f;
        }
    return im;
}

// Share of the field within `tol` pixels of the true vector (the block came
// from kShift pixels to the left: dx = -kShift, dy = 0).
float agreeing(const MotionField& mf, float tol) {
    int ok = 0, n = 0;
    for (int cy = 1; cy + 1 < mf.ch; ++cy)
        for (int cx = 2; cx + 2 < mf.cw; ++cx) {
            const float dx = mf.dx[size_t(cy) * mf.cw + cx], dy = mf.dy[size_t(cy) * mf.cw + cx];
            ok += std::fabs(dx + kShift) <= tol && std::fabs(dy) <= tol;
            ++n;
        }
    return n ? float(ok) / n : 0.f;
}
}  // namespace

int main() {
    int failures = 0;
    // (The flat patch slides with the picture: only its edges say so.)
    const Image prev = frame(0.f), cur = frame(kShift);
    for (float variety : {0.f, 0.6f}) {
        MotionSettings ms;
        ms.block = 8;
        ms.range = 16;
        ms.variety = variety;
        ms.seed = 3;
        ms.codec = true;
        const MotionField codec = estimateMotion(cur, prev, ms);
        ms.codec = false;
        const MotionField raw = estimateMotion(cur, prev, ms);
        const float a = agreeing(codec, 0.3f), b = agreeing(raw, 0.3f);
        std::printf("block variety %.1f: within 0.3 px of the true motion: codec %.0f%%, raw blocks %.0f%%\n",
                    variety, 100 * a, 100 * b);
        if (!(a > 0.9f)) { std::printf("FAIL: codec motion isn't sub-pixel and coherent\n"); ++failures; }
        if (!(b < 0.5f)) { std::printf("FAIL: raw blocks unexpectedly exact (bad test)\n"); ++failures; }
    }
    // The half-size search big pictures get: the same blocks, and the same
    // 2.5-pixel slide found (to the half pixel it can be exact).
    for (float variety : {0.f, 0.6f}) {
        MotionSettings ms;
        ms.block = 16;
        ms.range = 16;
        ms.variety = variety;
        ms.seed = 3;
        ms.codec = true;
        const MotionField full = estimateMotion(cur, prev, ms);
        ms.coarse = true;
        const MotionField half = estimateMotion(cur, prev, ms);
        const float a = agreeing(half, 0.3f);
        const bool sameShape = half.cell == full.cell && half.cw == full.cw && half.ch == full.ch &&
                               half.w == full.w && half.h == full.h && half.blocks.size() == full.blocks.size();
        std::printf("half-size search, block variety %.1f: within 0.3 px of the true motion: %.0f%%, %s\n", variety,
                    100 * a, sameShape ? "same blocks as the full-size search" : "DIFFERENT blocks");
        if (!(a > 0.9f)) { std::printf("FAIL: half-size search lost the motion\n"); ++failures; }
        if (variety == 0.f && !sameShape) { std::printf("FAIL: half-size search changed the block grid\n"); ++failures; }
    }
    std::printf(failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
