// crank_check: the hand crank and the timing shift do what a camera does.
#include <cmath>
#include <cstdio>
#include <vector>

#include "FlashEngine.h"

using namespace flash;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// A dark frame with one small light on it.
Image lamp(int w, int h, int lx, int ly) {
    Image im(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float* p = im.row(y) + size_t(x) * 4;
            const bool lit = std::abs(x - lx) <= 2 && std::abs(y - ly) <= 2;
            p[0] = p[1] = p[2] = lit ? 0.999f : 0.05f;
            p[3] = 1.f;
        }
    return im;
}
}  // namespace

int main() {
    // ---- the crank
    struct Case { Crank c; const char* what; };
    auto mk = [](float slow, float fast, float cycle, float rnd, uint32_t seed) {
        Crank c;
        c.on = true;
        c.slowest = slow;
        c.fastest = fast;
        c.normal = 24.f;
        c.cycle = cycle;
        c.randomness = rnd;
        c.seed = seed;
        return c;
    };
    const Case cases[] = {{mk(12, 32, 24, 0.5f, 1), "12 to 32 fps, the defaults"},
                          {mk(3, 36, 24, 0.f, 7), "3 to 36 fps, no randomness"},
                          {mk(3, 36, 60, 1.f, 3), "3 to 36 fps, all randomness, long cycle"},
                          {mk(3, 12, 24, 0.5f, 5), "3 to 12 fps: always slow"},
                          {mk(30, 48, 12, 0.3f, 9), "30 to 48 fps: always fast"}};
    for (const Case& cs : cases) {
        const Crank& c = cs.c;
        const int N = 4000;
        const double reach = crankReach(c), mean = crankMean(c);
        const double lo = c.slowest / c.normal, hi = c.fastest / c.normal;
        bool rises = true, near = true, inRange = true, matches = true;
        double slowest = 1e9, fastest = 0, prev = crankTime(c, 0.0);
        for (int n = 1; n <= N; ++n) {
            const double tau = crankTime(c, n), rate = crankRate(c, tau);
            rises = rises && tau > prev;
            near = near && std::fabs(tau - n) <= reach + 1e-6;
            inRange = inRange && rate >= lo - 1e-6 && rate <= hi + 1e-6;
            // The action advances (average speed / speed) frames per frame shown.
            const double step = (crankTime(c, n + 0.01) - crankTime(c, n - 0.01)) / 0.02;
            matches = matches && std::fabs(step * rate / mean - 1.0) < 0.02;
            slowest = std::min(slowest, rate);
            fastest = std::max(fastest, rate);
            prev = tau;
        }
        const double length = (crankTime(c, N) - crankTime(c, 0)) / N;
        std::printf("%s:\n      runs %.1f to %.1f fps (average %.1f), never more than %.1f frames from a steady camera\n",
                    cs.what, slowest * c.normal, fastest * c.normal, mean * c.normal, reach);
        check(rises, "time only runs forward");
        check(near && std::fabs(length - 1.0) < 0.01, "the clip keeps its length");
        check(inRange, "the speed stays between Slowest and Fastest");
        check(matches, "the action runs fast when the camera is slow, in proportion");
        check(fastest - slowest > 0.5 * (hi - lo) * (c.randomness > 0.9f ? 0.6 : 1.0), "the speed really swings across the range");
        if (&cs == &cases[0]) check(std::fabs(mean - 1.0) < 1e-6, "its average is normal speed");
    }
    {
        const Crank c = mk(3, 36, 24, 0.f, 7);
        double lowest = 1e9, highest = 0;
        for (int n = 0; n < 2000; ++n) {
            const double r = crankRate(c, n * 0.05);
            lowest = std::min(lowest, r);
            highest = std::max(highest, r);
        }
        check(std::fabs(lowest * 24 - 3) < 0.05 && std::fabs(highest * 24 - 36) < 0.05,
              "no randomness: every swing goes all the way to Slowest and Fastest");
        bool periodic = true;
        for (int n = 0; n < 200; ++n)
            periodic = periodic && std::fabs((crankTime(c, n + 24) - crankTime(c, n)) - 24.0) < 1e-6;
        check(periodic, "... and every cycle is the same");
        Crank off = c;
        off.on = false;
        check(crankTime(off, 123.0) == 123.0 && crankRate(off, 55.5) == 1.0, "off: a motor");
        Crank still = mk(24, 24, 24, 0.5f, 1);
        check(crankTime(still, 77.0) == 77.0 && crankRate(still, 5.0) == 1.0, "Slowest = Fastest = Normal: nothing changes");
        Crank a = mk(12, 32, 24, 1.f, 1), b = a;
        b.seed = 2;
        check(crankTime(a, 77.0) == crankTime(a, 77.0) && std::fabs(crankTime(a, 77.0) - crankTime(b, 77.0)) > 1e-3,
              "seed changes the pattern, and only the seed");
    }

    // ---- the in-between picture: a bar at x=40 then x=60 is at x=50 half way
    {
        const int w = 160, h = 90;
        auto bar = [&](int bx) {
            Image im(w, h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    float* p = im.row(y) + size_t(x) * 4;
                    const float tex = 0.25f + 0.1f * std::sin(y * 0.4f);
                    p[0] = p[1] = p[2] = (x >= bx && x < bx + 12 && y > 20 && y < 70) ? 0.9f : tex;
                    p[3] = 1.f;
                }
            return im;
        };
        Exposure ex(0.5, 0.f, kRec709, 2, true);
        ex.add(bar(40), 0);
        ex.add(bar(50), 1);
        Image mid;
        ex.finish(mid);
        double sum = 0, sx = 0;
        for (int x = 0; x < w; ++x) {
            const double v = std::max(0.0, double(mid.row(45)[size_t(x) * 4]) - 0.4);
            sum += v;
            sx += v * x;
        }
        const double centre = sum > 0 ? sx / sum : -1;
        std::printf("      bar centre half way between frames: x = %.1f (frames have it at 45.5 and 55.5)\n", centre);
        check(std::fabs(centre - 50.5) < 1.5, "a frame taken between two source frames shows the in-between picture");
        check(mid.row(45)[size_t(42) * 4] < 0.5f && mid.row(45)[size_t(59) * 4] < 0.5f, "... not the two frames on top of each other");
    }

    // ---- timing shift
    {
        const int w = 64, h = 200, lx = 32, ly = 100;
        Look lk;
        lk.upSign = -1;  // rows top-down here: "up" is toward row 0
        lk.fog = lk.halation = lk.leak = lk.unevenness = 0.f;
        Image same = lamp(w, h, lx, ly);
        render(same, 0.f, lk, same);
        check(same.px == lamp(w, h, lx, ly).px, "timing shift off: the picture is untouched");

        lk.shiftAmount = 0.3f;
        lk.shiftLength = 60.f;
        lk.shiftDirection = +1;
        lk.shiftWrap = false;
        Image up = lamp(w, h, lx, ly);
        render(up, 0.f, lk, up);
        auto at = [&](const Image& im, int y) { return im.row(y)[size_t(lx) * 4]; };
        std::printf("      light at row %d; rows above it %.3f %.3f %.3f, row below %.3f, far above %.3f\n", ly,
                    at(up, ly - 10), at(up, ly - 30), at(up, ly - 55), at(up, ly + 20), at(up, ly - 80));
        check(at(up, ly - 10) > 0.2f && at(up, ly - 30) > at(up, ly - 55), "a light streaks up the frame, fading");
        check(at(up, ly - 10) > at(up, ly - 30), "brightest next to the light");
        check(std::fabs(at(up, ly + 20) - 0.05f) < 0.01f && std::fabs(at(up, ly - 80) - 0.05f) < 0.01f,
              "nothing below the light, nothing past the streak's length");
        check(at(up, ly) > 0.99f, "the light itself stays as bright");
        check(std::fabs(up.row(ly + 40)[4] - 0.05f) < 0.001f && std::fabs(up.row(ly - 90)[4] - 0.05f) < 0.001f,
              "an even area comes out exactly as it went in");
        check(std::fabs(up.row(ly - 10)[size_t(lx + 10) * 4] - 0.05f) < 0.01f, "the streak is straight");

        lk.shiftDirection = -1;
        Image down = lamp(w, h, lx, ly);
        render(down, 0.f, lk, down);
        check(at(down, ly + 10) > 0.2f && std::fabs(at(down, ly - 20) - 0.05f) < 0.01f, "Down: the streak runs the other way");

        lk.shiftDirection = 0;
        Image both = lamp(w, h, lx, ly);
        render(both, 0.f, lk, both);
        check(at(both, ly + 10) > 0.15f && std::fabs(at(both, ly + 10) - at(both, ly - 10)) < 0.01f,
              "Up & Down: the same streak both ways");

        lk.shiftDirection = +1;
        lk.shiftFalloff = 0.f;
        Image flat = lamp(w, h, lx, ly);
        render(flat, 0.f, lk, flat);
        check(std::fabs(at(flat, ly - 10) - at(flat, ly - 30)) < 0.01f && at(flat, ly - 30) > 0.2f &&
                  at(flat, ly - 50) < at(flat, ly - 30) - 0.02f && at(flat, ly - 50) > 0.1f,
              "Falloff 0: the streak is even along its length, easing out at the far end");

        lk.shiftSoften = 8.f;
        Image softS = lamp(w, h, lx, ly);
        render(softS, 0.f, lk, softS);
        lk.shiftSoften = 1.f;
        check(softS.row(ly - 20)[size_t(lx + 6) * 4] > 0.08f && softS.row(ly - 20)[size_t(lx + 6) * 4] < at(softS, ly - 20) &&
                  flat.row(ly - 20)[size_t(lx + 6) * 4] < 0.06f,
              "Streak Softness: the streak is a soft column, wider than the light");
        lk.shiftFalloff = 1.f;

        // Ghost: the light again at the far end of the travel, smeared back
        // toward the real one (not a clean copy, which shows hard edges).
        lk.shiftGhost = 1.f;
        Image ghost = lamp(w, h, lx, ly);
        render(ghost, 0.f, lk, ghost);
        lk.shiftGhost = 0.f;
        std::printf("      all ghost: %.3f at the far end (60 rows up), %.3f at 45, %.3f at 20, %.3f beyond (70)\n",
                    at(ghost, ly - 60), at(ghost, ly - 45), at(ghost, ly - 20), at(ghost, ly - 70));
        check(at(ghost, ly - 60) > 0.3f && at(ghost, ly - 60) > at(ghost, ly - 45) &&
                  at(ghost, ly - 45) > at(ghost, ly - 20) && std::fabs(at(ghost, ly - 70) - 0.05f) < 0.01f,
              "Ghost: a second picture at the end of the travel, densest there, thinning back");
        check(at(ghost, ly - 45) > 0.08f, "... smeared along the travel, not a clean copy");

        // Cleanup: a mid-grey frame smears everywhere without it; with it the
        // grey is left alone and the light still streaks.
        auto greyLamp = [&] {
            Image im = lamp(w, h, lx, ly);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    if (im.row(y)[size_t(x) * 4] < 0.5f)
                        for (int c = 0; c < 3; ++c) im.row(y)[size_t(x) * 4 + c] = y < 60 ? 0.5f : 0.3f;
            return im;
        };
        Image veil = greyLamp(), clean = greyLamp();
        render(veil, 0.f, lk, veil);
        lk.shiftCleanup = 0.7f;
        render(clean, 0.f, lk, clean);
        lk.shiftCleanup = 0.f;
        // (Row 50 is in the lighter band; the darker grey below it smears up into it.)
        std::printf("      grey 0.50 above a 0.30 band: %.3f smeared, %.3f with Cleanup; the light's streak %.3f\n",
                    veil.row(50)[4], clean.row(50)[4], at(clean, ly - 10));
        check(std::fabs(veil.row(50)[4] - 0.5f) > 0.004f, "without Cleanup the whole picture smears");
        check(std::fabs(clean.row(50)[4] - 0.5f) < 0.002f && std::fabs(clean.row(70)[4] - 0.3f) < 0.002f,
              "with Cleanup the rest of the picture is left exactly alone");
        check(at(clean, ly - 10) > at(clean, ly + 10) + 0.1f, "with Cleanup the light still streaks");

        lk.shiftWrap = true;
        Image top = lamp(w, h, lx, 10);  // near the top: the streak leaves the frame
        render(top, 0.f, lk, top);
        check(at(top, h - 10) > 0.08f, "Into Next Frame: a streak leaving the top comes in at the bottom");

        Look roll = Look();
        roll.upSign = -1;
        roll.shiftRoll = 7;
        Image moved = lamp(w, h, lx, ly);
        render(moved, 0.f, roll, moved);
        check(at(moved, ly - 7) > 0.9f && at(moved, ly) < 0.1f, "Shake: the whole frame moves up");
    }
    std::printf(failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
