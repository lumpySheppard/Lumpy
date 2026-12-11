// broken_pixel_check: a pixel that is not a number, or infinite, must never
// crash the render or leak into the picture. Hosts do hand these over now and
// then (a divide by zero in a node upstream), and a crash here takes the host
// down with it.
#include <cmath>
#include <cstdio>
#include <limits>

#include "GateEngine.h"

using namespace gate;

int main() {
    const int w = 192, h = 108;
    int failures = 0;
    const float bad[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity(), 1e30f};
    for (int preset = kLookCustom; preset < kLookCount; ++preset)
        for (int shape = 0; shape < (preset == kLookCustom ? 4 : 1); ++shape)
            for (float b : bad) {
                Image in(w, h);
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        float* p = in.row(y) + size_t(x) * 4;
                        p[0] = p[1] = p[2] = 0.1f;
                        p[3] = 1.f;
                        // A light in the margin on every side, each with a broken pixel in it.
                        const bool lit = (std::abs(x - 96) < 4 && (y < 4 || y >= h - 4)) ||
                                         (std::abs(y - 54) < 4 && (x < 4 || x >= w - 4));
                        if (lit) p[0] = p[1] = p[2] = 1.5f;
                    }
                for (int k = 0; k < 3; ++k) {
                    in.row(1)[size_t(96) * 4 + k] = b;
                    in.row(h - 2)[size_t(95) * 4 + k] = b;
                    in.row(54)[size_t(1) * 4 + k] = b;
                    in.row(53)[size_t(w - 2) * 4 + k] = b;
                }
                Settings s;
                s.isolate = 0.f;
                s.time = 7.f;
                Look custom;
                custom.shape = shape;
                for (EdgePair& pr : s.pair) pr.a = pr.b = presetLook(preset, custom);
                Image out;
                render(in, s, out);
                int broken = 0;
                for (float v : out.px) broken += !std::isfinite(v);
                if (broken || out.w != w || out.h != h) {
                    std::printf("FAIL: look %s shape %d with a pixel of %g: %d broken values out\n", lookName(preset),
                                shape, double(b), broken);
                    ++failures;
                }
            }
    std::printf(failures ? "FAILED\n" : "OK: no crash, nothing broken in the output\n");
    return failures ? 1 : 0;
}
