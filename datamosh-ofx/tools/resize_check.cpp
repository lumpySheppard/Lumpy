// resize_check: shrink() and enlargeRow(), what Mosh Resolution works with.
//
// - Each small pixel is the average of the block it stands for, and a frame
//   whose size doesn't divide evenly keeps its last part-block.
// - A NaN or infinite pixel is left out of the average: it must not reach
//   the mosh (where the motion would drag it all over the picture). A block
//   with nothing usable comes out black.
// - Down and back up leaves a flat picture as it was (to float rounding), and a smooth
//   one close to it, in the same place (no half-pixel shift).
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include "MoshEngine.h"

using namespace mosh;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    // Averages, and the part-block at the edge (7 x 5 by 2 -> 4 x 3).
    {
        Image im(7, 5);
        for (int y = 0; y < 5; ++y)
            for (int x = 0; x < 7; ++x)
                for (int c = 0; c < 4; ++c) im.row(y)[x * 4 + c] = float(x + 10 * y + 100 * c);
        Image s;
        shrink(im, 2, s);
        check(s.w == 4 && s.h == 3, "size rounds up");
        check(s.row(0)[0] == (0.f + 1 + 10 + 11) / 4, "pixel is the average of its block");
        check(s.row(2)[3 * 4] == 46.f, "last part-block is its one pixel");
        check(s.row(1)[2 * 4 + 2] == 200.f + (24.f + 25 + 34 + 35) / 4, "every channel averaged");
        Image c;
        shrink(im, 1, c);
        check(c.w == 7 && c.h == 5 && c.px == im.px, "factor 1 is a plain copy");
    }

    // NaN and infinity are left out.
    {
        const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
        Image im(4, 2);
        for (float& v : im.px) v = 0.5f;
        im.row(0)[0] = nan;      // one bad sample in the first block
        im.row(1)[1 * 4 + 1] = inf;
        for (int y = 0; y < 2; ++y)  // the whole second block, every channel
            for (int x = 2; x < 4; ++x)
                for (int c = 0; c < 4; ++c) im.row(y)[x * 4 + c] = (x + y) % 2 ? nan : -inf;
        Image s;
        shrink(im, 2, s);
        bool finite = true;
        for (float v : s.px) finite = finite && std::isfinite(v);
        check(finite, "no NaN or infinity comes out");
        check(s.row(0)[0] == 0.5f && s.row(0)[1] == 0.5f, "bad samples left out of the average");
        check(s.row(0)[4] == 0.f && s.row(0)[7] == 0.f, "a block with nothing usable is black");
    }

    // Down and back up.
    for (int f : {2, 4}) {
        const int W = 64, H = 40;
        Image flat(W, H), ramp(W, H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
                for (int c = 0; c < 4; ++c) {
                    flat.row(y)[x * 4 + c] = 0.25f + 0.1f * c;
                    ramp.row(y)[x * 4 + c] = 0.01f * x + 0.02f * y;
                }
        Image sf, sr;
        shrink(flat, f, sf);
        shrink(ramp, f, sr);
        std::vector<float> row(size_t(W) * 4);
        bool exact = true;
        double err = 0, bias = 0;
        int n = 0;
        for (int y = 0; y < H; ++y) {
            enlargeRow(sf, f, y, W, row.data());
            for (int i = 0; i < W * 4; ++i)
                exact = exact && std::fabs(row[size_t(i)] - flat.px[size_t(y) * W * 4 + size_t(i)]) < 1e-6f;
            enlargeRow(sr, f, y, W, row.data());
            // Away from the edges (clamped there), a ramp comes back as it was.
            for (int x = f; x < W - f; ++x) {
                if (y < f || y >= H - f) continue;
                const double d = row[size_t(x) * 4] - ramp.row(y)[x * 4];
                err = std::max(err, std::fabs(d));
                bias += d;
                ++n;
            }
        }
        char what[96];
        std::snprintf(what, sizeof what, "factor %d: flat picture comes back as it was", f);
        check(exact, what);
        std::snprintf(what, sizeof what, "factor %d: ramp comes back in place (max error %.5f, mean %.5f)", f, err,
                      bias / n);
        check(err < 1e-4 && std::fabs(bias / n) < 1e-5, what);
    }

    std::printf(failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
