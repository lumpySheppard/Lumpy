// crank_check: the hand crank and the timing shift do what a camera does.
#include <algorithm>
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
    // Each case twice: True Speed (the camera as a hand turns it: the footage
    // goes by at its average speed, so the shot can end early or late) and
    // Keep Length (Fastest set to balance Slowest: the shot keeps its length).
    for (const Case& cs0 : cases)
        for (bool keep : {false, true}) {
        Crank c = cs0.c;
        c.keepLength = keep;
        const int N = 4000;
        const double reach = crankReach(c), mean = crankMean(c);
        const double lo = std::min(c.slowest / c.normal, keep ? 1.0f : 1e9f), hi = crankFastestUsed(c) / c.normal;
        bool rises = true, near = true, inRange = true, matches = true;
        double slowest = 1e9, fastest = 0, prev = crankTime(c, 0.0);
        for (int n = 1; n <= N; ++n) {
            const double tau = crankTime(c, n), rate = crankRate(c, tau);
            rises = rises && tau > prev;
            near = near && std::fabs(tau - n / mean) <= reach + 1e-6;
            inRange = inRange && rate >= lo - 1e-6 && rate <= hi + 1e-6;
            // Each frame shown takes 1 / speed frames of the action: the
            // action runs fast when the camera is slow.
            const double step = (crankTime(c, n + 0.01) - crankTime(c, n - 0.01)) / 0.02;
            matches = matches && std::fabs(step * rate - 1.0) < 0.02;
            slowest = std::min(slowest, rate);
            fastest = std::max(fastest, rate);
            prev = tau;
        }
        const double used = (crankTime(c, N) - crankTime(c, 0)) / N;  // footage per frame shown
        std::printf("%s, %s:\n      runs %.1f to %.1f fps (average %.1f), plays x%.2f, never more than %.1f frames off that\n",
                    cs0.what, keep ? "Keep Length" : "True Speed", slowest * c.normal, fastest * c.normal,
                    mean * c.normal, used, reach);
        check(rises, "time only runs forward");
        check(matches, "the action runs fast when the camera is slow, in proportion");
        check(inRange, "the speed stays between Slowest and Fastest");
        if (keep) {
            check(near && std::fabs(used - 1.0) < 0.01 && std::fabs(mean - 1.0) < 1e-9, "Keep Length: the clip keeps its length");
            const double want = c.slowest <= c.normal ? 2.0 * c.normal - c.slowest : c.normal;
            check(std::fabs(crankFastestUsed(c) - want) < 1e-3, "Keep Length: Fastest is set to balance Slowest");
        } else {
            check(std::fabs(mean - 0.5 * (c.slowest + c.fastest) / c.normal) < 1e-9,
                  "True Speed: the average speed is the middle of the swing, as a hand gives it");
            check(near && std::fabs(used * mean - 1.0) < 0.01, "True Speed: the footage goes by at the camera's average speed");
            check(fastest - slowest > 0.5 * (hi - lo) * (c.randomness > 0.9f ? 0.6 : 1.0), "the speed really swings across the range");
        }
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
            periodic = periodic && std::fabs((crankTime(c, n + 24 * crankMean(c)) - crankTime(c, n)) - 24.0) < 1e-6;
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

    // ---- jolts: the hand catches now and then. The frame taken then is slow
    // (bright, blurred, the action leaps on), it settles back, and the time is
    // made up after, so the clip still keeps its length.
    {
        // minShare: at least this share of the jolts asked for must show.
        // slower: a jolt is a frame taken at under this share of the speed the
        // crank would have had without jolts (frequent jolts are shallower).
        // flareExtra: frames a typical flare may run past its recovery
        // (catches so close together that they run into one another).
        struct JCase { Crank c; const char* what; double minShare; double slower; int flareExtra = 0; };
        auto mkj = [&](float slow, float fast, float cycle, float jolts, float jfps, float rec, uint32_t seed) {
            Crank c = mk(slow, fast, cycle, 0.5f, seed);
            c.jolts = jolts;
            c.joltFps = jfps;
            c.joltRecovery = rec;
            return c;
        };
        const JCase jcases[] = {{mkj(12, 32, 8, 1.5f, 4, 2.5f, 1), "Rough Hand", 0.8, 0.6},
                                {mkj(12, 48, 4, 3.5f, 3, 1, 2), "Wild Hand", 0.8, 0.75},
                                {mkj(24, 24, 24, 2, 6, 3, 3), "jolts on a steady camera", 0.8, 0.6},
                                {mkj(12, 32, 24, 0.5f, 2, 12, 4), "rare, deep, slow to settle", 0.8, 0.6},
                                // (At the controls' limits the jolts have to be shallow to fit, and
                                // some barely stand out from the swing: about two thirds show clearly.
                                // With True Speed the camera averages about 15 fps, so a catch comes
                                // every two or three frames and neighbours can run together.)
                                {mkj(12, 32, 24, 6, 2, 0.5f, 5), "as many and as deep as the controls go: shallow", 0.6, 0.9, 1}};
        for (const JCase& jc0 : jcases)
            for (bool keep : {false, true}) {
            JCase jc = jc0;
            jc.c.keepLength = keep;
            const Crank& c = jc.c;
            const int N = 4000;
            const double reach = crankReach(c), mean = crankMean(c);
            bool rises = true, near = true, moving = true, matches = true;
            int events = 0, longest = 0, run = 0;
            std::vector<int> runs;  // how many frames each flare lasted
            double prev = crankTime(c, 0.0), slowest = 1e9;
            double darkest = 0;  // stops, against the crank without jolts
            double drift = 0;    // how far the action is from the edit, on average (signed)
            for (int n = 1; n <= N; ++n) {
                const double tau = crankTime(c, n), rate = crankRate(c, tau);
                rises = rises && tau > prev;
                near = near && std::fabs(tau - n / mean) <= reach + 1e-6;
                moving = moving && rate > 0.03;
                drift += (tau - n / mean) / N;
                // The action follows the film's pace (the speed, and the
                // evening out of each jolt's loss).
                const double step = (crankTime(c, n + 0.01) - crankTime(c, n - 0.01)) / 0.02;
                matches = matches && std::fabs(step * crankPace(c, tau) - 1.0) < 0.05;
                {
                    Crank swingOnly = c;
                    swingOnly.jolts = 0.f;
                    darkest = std::min(darkest, std::log2(crankRate(swingOnly, tau) / rate));
                }
                // A frame taken at well under the speed the crank would have
                // had without jolts: a jolt.
                Crank plain = c;
                plain.jolts = 0.f;
                const bool caught = rate < jc.slower * crankRate(plain, tau);
                if (caught && run == 0) ++events;
                if (!caught && run > 0) runs.push_back(run);
                run = caught ? run + 1 : 0;
                longest = std::max(longest, run);
                slowest = std::min(slowest, rate);
                prev = tau;
            }
            const double used = (crankTime(c, N) - crankTime(c, 0)) / N;
            const double perSecond = events * c.normal / N;
            Crank noJolts = c;
            noJolts.jolts = 0.f;
            std::printf("%s, %s (%.1f a second asked):\n      %.2f a second seen, slowest %.1f fps, longest flare %d "
                        "frames, average %.1f fps, plays x%.2f, Fastest %.1f, never more than %.1f frames off\n",
                        jc.what, keep ? "Keep Length" : "True Speed", c.jolts, perSecond, slowest * c.normal, longest,
                        mean * c.normal, used, crankFastestUsed(c), reach);
            check(rises, "time only runs forward");
            if (keep) {
                check(near && std::fabs(used - 1.0) < 0.01 && std::fabs(mean - 1.0) < 1e-9,
                      "Keep Length: the clip keeps its length, jolts and all");
            } else {
                check(near && std::fabs(used * mean - 1.0) < 0.01, "True Speed: the footage goes by at the camera's average speed");
                check(crankMean(c) < crankMean(noJolts) - 0.005, "True Speed: jolts lose time for good: the shot plays faster");
            }
            check(moving, "the camera never stops");
            check(matches, "the action runs fast when the camera is slow, in proportion");
            // (A second of the camera's own time: with True Speed a camera
            // slow on average fits more of them into a second on screen.)
            check(perSecond / used > jc.minShare * c.jolts && perSecond / used < 1.2 * c.jolts,
                  "jolts come about as often as asked");
            // (Two catches can now and then land back to back and run together:
            // so the typical flare, 19 in 20.)
            std::sort(runs.begin(), runs.end());
            const int typical = runs.empty() ? 0 : runs[runs.size() * 95 / 100];
            std::printf("      typical flare %d frames\n", typical);
            check(!runs.empty() && typical <= int(std::ceil(c.joltRecovery)) + 2 + (keep ? 0 : jc.flareExtra),
                  "a flare lasts about its recovery, no longer");
            check(std::fabs(drift) < 1.0, "the action stays centred: on average under a frame ahead or behind");
            check(darkest > -1e-9, "no frame is darker than the swing alone makes it (no dark stretch after a flare)");
        }
        Crank a = mkj(12, 32, 4, 2, 5, 2, 1), b = a;
        b.seed = 2;
        check(crankTime(a, 77.0) == crankTime(a, 77.0) && std::fabs(crankTime(a, 77.0) - crankTime(b, 77.0)) > 1e-3,
              "jolts: seed changes the pattern, and the same seed gives the same jolts");
        Crank none = a;
        none.jolts = 0.f;
        Crank plain = mk(12, 32, 4, 0.5f, 1);
        check(crankTime(none, 77.3) == crankTime(plain, 77.3) && crankRate(none, 33.1) == crankRate(plain, 33.1),
              "Jolts 0: exactly the crank there was before");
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

    // ---- the smear (Real Frames' longer exposure): one real frame streaked
    // along its own motion. A textured block (things in footage have detail;
    // a blank one gives the motion nothing to go on) moving across a textured
    // ground, exposed a frame longer: its edges stretch by its travel, the
    // light is kept, and there is one block, never a second copy.
    {
        std::printf("Smear\n");
        const int w = 320, h = 180;
        auto bar = [&](int bx) {
            Image im(w, h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    float* p = im.row(y) + size_t(x) * 4;
                    const bool in = x >= bx && x < bx + 48 && y > 40 && y < 140;
                    p[0] = p[1] = p[2] = in ? 0.7f + 0.2f * std::sin((x - bx) * 0.7f) * std::cos(y * 0.5f)
                                            : 0.2f + 0.08f * std::sin(x * 0.9f + y * 0.3f);
                    p[3] = 1.f;
                }
            return im;
        };
        auto spread = [&](const Image& o) {  // pixels on row 90 part way between ground and block
            int n = 0;
            for (int x = 60; x < 260; ++x) {
                const float v = o.row(90)[size_t(x) * 4];
                n += v > 0.33f && v < 0.6f;
            }
            return n;
        };
        auto solid = [&](const Image& o) {  // the block's own middle stays whole: no gap, no second copy
            float least = 1.f;
            for (int x = 128; x < 160; ++x) least = std::min(least, o.row(90)[size_t(x) * 4]);
            return least;
        };
        const Image orig = bar(120);
        int spreads[2] = {0, 0};
        bool kept = true, whole = true;
        for (int i = 0; i < 2; ++i) {
            const int mv = i ? 24 : 8;
            const Image before = bar(120 - mv), after = bar(120 + mv);
            Image out;
            smearExposure(bar(120), &before, &after, 0.0, 1.f, kLinearScene, out);
            double lo = 0, lm = 0;
            for (int y = 50; y < 130; ++y)
                for (int x = 60; x < 260; ++x) {
                    lo += out.row(y)[size_t(x) * 4];
                    lm += orig.row(y)[size_t(x) * 4];
                }
            spreads[i] = spread(out);
            std::printf("      moving %d pixels a frame: light kept %.4f, edges spread over %d pixels, middle never under %.2f\n",
                        mv, lo / lm, spreads[i], solid(out));
            kept = kept && std::fabs(lo / lm - 1.0) < 0.01;
            whole = whole && solid(out) > 0.45f;
        }
        check(kept, "the smear keeps the light: the streak holds just what the frame had");
        check(spreads[1] > spreads[0] + 8, "the faster it moves, the longer the streak");
        check(whole, "one block, streaked: its middle stays whole, no second copy");
        const Image before = bar(112), after = bar(128);
        Image same;
        smearExposure(bar(120), &before, &after, 0.0, 0.f, kLinearScene, same);
        check(same.px == orig.px, "no extra exposure: the real frame, exactly as shot");
        Image still;
        const Image b2 = bar(120), a2 = bar(120);
        smearExposure(bar(120), &b2, &a2, 0.0, 2.f, kLinearScene, still);
        double diff = 0;
        for (size_t i = 0; i < still.px.size(); ++i) diff = std::max(diff, double(std::fabs(still.px[i] - orig.px[i])));
        check(diff < 1e-4, "nothing moving: nothing smears");
        Image withNaN = bar(120);
        withNaN.row(90)[size_t(140) * 4] = std::nanf("");
        Image nanOut;
        smearExposure(std::move(withNaN), &before, &after, 0.0, 1.f, kRec709, nanOut);
        bool finite = true;
        for (float v : nanOut.px) finite = finite && std::isfinite(v);
        check(finite, "a value that isn't a number isn't smeared into its neighbours");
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
    // ---- Real Frames: frames added as film adds them, nothing made up.
    {
        Image a(8, 4), b(8, 4);
        for (size_t i = 0; i < a.px.size(); ++i) {
            a.px[i] = 0.2f;
            b.px[i] = 0.8f;
        }
        Image one;
        {
            FrameBlend fb(kLinearScene);
            Image c = a;
            fb.add(std::move(c), 1.f);
            fb.finish(one);
        }
        check(one.px == a.px, "Real Frames: a single frame comes back exactly as it was");
        Image two;
        {
            FrameBlend fb(kLinearScene);
            Image c = a, d = b;
            fb.add(std::move(c), 0.25f);
            fb.add(std::move(d), 0.75f);
            fb.finish(two);
        }
        check(std::fabs(two.px[0] - (0.25f * 0.2f + 0.75f * 0.8f)) < 1e-5f, "Real Frames: frames added by how long the shutter was open for each");
        Image enc;
        {
            FrameBlend fb(kRec709);
            Image c = a, d = b;
            fb.add(std::move(c), 0.5f);
            fb.add(std::move(d), 0.5f);
            fb.finish(enc);
        }
        const float lin = 0.5f * (toLinear(0.2f, kRec709) + toLinear(0.8f, kRec709));
        check(std::fabs(enc.px[0] - fromLinear(lin, kRec709)) < 2e-3f, "Real Frames: added in linear light, as light adds up on film");
        Image bad = b, withNaN;
        bad.px[5] = std::nanf("");
        {
            FrameBlend fb(kLinearScene);
            Image c = a;
            fb.add(std::move(c), 0.5f);
            fb.add(std::move(bad), 0.5f);
            fb.finish(withNaN);
        }
        bool finite = true;
        for (float v : withNaN.px) finite = finite && std::isfinite(v);
        check(finite, "Real Frames: a value that isn't a number doesn't spread");
    }
    {
        // True Speed: a camera cranked slow throughout (6 to 24 fps against
        // 24) gets through the footage early, by its average speed, starting
        // from Start Frame. Where the swing balances around normal it is the
        // same as Keep Length.
        std::printf("True Speed\n");
        for (float jolts : {0.f, 2.f}) {
            Crank c = mk(6, 24, 12, 0.5f, 3);
            c.jolts = jolts;
            c.start = 100.0;  // (True Speed is the default)
            const double mean = crankMean(c);
            bool rises = true;
            double prev = crankTime(c, 0.0);
            for (double n = 0.5; n <= 400.0; n += 0.5) {
                const double tt = crankTime(c, n);
                rises = rises && tt > prev;
                prev = tt;
            }
            const double through = (crankTime(c, 2100.0) - 100.0) / 2000.0;
            std::printf("      jolts %.0f: average speed %.3f x normal; footage used %.3f frames per frame (want %.3f)\n",
                        jolts, mean, through, 1.0 / mean);
            check(std::fabs(crankTime(c, 100.0) - 100.0) <= crankReach(c) + 1e-6, "True Speed: the action is level with the footage at Start Frame (give or take the swing)");
            check(mean < 0.8 && std::fabs(through * mean - 1.0) < 0.02, "True Speed: gets through the footage early, by the camera's average speed");
            check(rises, "True Speed: time only runs forward");
            Crank k = c;
            k.keepLength = true;
            check(std::fabs((crankTime(k, 2100.0) - 2100.0)) < crankReach(k) + 1e-6, "Keep Length: the same crank keeps the clip's length");
        }
        Crank tb = mk(12, 36, 24, 0.5f, 1);  // averages 24 by itself
        Crank bal = tb;
        bal.keepLength = true;
        tb.start = 0.0;
        bool same = true;
        for (double n = 0; n < 500; n += 7) same = same && std::fabs(crankTime(bal, n) - crankTime(tb, n)) < 1e-6;
        check(same, "True Speed: a swing that averages normal speed by itself is the same as Keep Length");
    }
    {
        // Holds: now and then the hand settles at one speed (under or over
        // normal) for a while. True Speed keeps what each gains or loses;
        // Keep Length answers each with one as far the other way.
        std::printf("Holds\n");
        for (bool keep : {false, true})
            for (float jolts : {0.f, 1.5f}) {
                Crank c = mk(8, 40, 12, 0.5f, 4);
                c.holds = 8.f;
                c.holdLength = 36.f;
                c.jolts = jolts;
                c.keepLength = keep;
                c.start = 0.0;
                const int N = 4000;
                const double mean = crankMean(c), reach = crankReach(c);
                bool rises = true, near = true;
                double prev = crankTime(c, 0.0);
                std::vector<int> runs;
                std::vector<double> speeds, off;
                int run = 0, inHold = 0;
                double lastH = 0;
                for (int n = 1; n <= N; ++n) {
                    const double tau = crankTime(c, n), rate = crankRate(c, tau), H = crankHoldFps(c, tau);
                    rises = rises && tau > prev;
                    prev = tau;
                    if (keep) near = near && std::fabs(tau - n) <= reach + 1e-6;
                    if (H > 0) {
                        ++inHold;
                        if (jolts == 0.f) off.push_back(std::fabs(std::log2(rate * c.normal / H)));
                    }
                    if (H > 0 && std::fabs(H - lastH) < 1e-9) ++run;
                    else {
                        if (run > 0) runs.push_back(run);
                        run = H > 0 ? 1 : 0;
                        if (H > 0) speeds.push_back(H);
                    }
                    lastH = H;
                }
                const double camera = crankTime(c, N) - crankTime(c, 0);  // frames of the camera's own time
                const double used = camera / N;
                const double perMinute = speeds.size() / (camera / (60.0 * c.normal));
                std::sort(off.begin(), off.end());
                std::vector<int> sorted = runs;
                std::sort(sorted.begin(), sorted.end());
                int under = 0, over = 0, answered = 0;
                for (double H : speeds) (H < c.normal ? under : over)++;
                for (size_t i = 0; i + 1 < speeds.size(); i += 2)
                    if ((speeds[i] - c.normal) * (speeds[i + 1] - c.normal) < 0) ++answered;
                std::printf("      %s, jolts %.1f: %zu holds (%.1f a minute of the camera's time), %d under and %d over "
                            "normal, typical %d frames on screen, %d%% of frames held, plays x%.2f\n",
                            keep ? "Keep Length" : "True Speed", jolts, speeds.size(), perMinute, under, over,
                            sorted.empty() ? 0 : sorted[sorted.size() / 2], inHold * 100 / N, used);
                check(rises, "holds: time only runs forward");
                check(under > 0 && over > 0, "holds: some under normal speed, some over");
                if (jolts == 0.f && !off.empty())
                    check(off[off.size() / 2] < 0.15 && off[off.size() * 9 / 10] < 0.5,
                          "holds: while holding, the camera stays at the held speed (a little wobble)");
                if (keep) {
                    check(near && std::fabs(used - 1.0) < 0.01, "holds, Keep Length: the clip keeps its length");
                    check(answered * 2 >= int(speeds.size()) - 2,
                          "holds, Keep Length: each hold is answered by one the other side of normal");
                } else {
                    check(perMinute > 0.7 * c.holds && perMinute < 1.2 * c.holds, "holds: about as many a minute as asked");
                    check(!sorted.empty() && sorted[sorted.size() / 2] >= 0.5 * c.holdLength &&
                              sorted[sorted.size() / 2] <= 1.6 * c.holdLength,
                          "holds: a typical hold lasts about Hold Length on screen");
                    // (Over a few thousand frames there are only a couple of
                    // dozen holds, each different: about. Over forty
                    // thousand, closely.)
                    const double longRun = (crankTime(c, 40000.0) - crankTime(c, 0.0)) / 40000.0;
                    std::printf("      plays x%.3f over 40000 frames, against x%.3f from the average speed\n", longRun, 1.0 / mean);
                    check(std::fabs(used * mean - 1.0) < 0.1 && std::fabs(longRun * mean - 1.0) < 0.03,
                          "holds, True Speed: the footage goes by at the camera's average speed, holds and all");
                    check(std::fabs(crankTime(c, 0.0)) <= reach + 1e-6,
                          "holds, True Speed: the action is level with the footage at Start Frame");
                }
            }
        Crank a = mk(8, 40, 12, 0.5f, 4), b = a;
        b.holdLength = 90.f;
        check(crankTime(a, 321.0) == crankTime(b, 321.0), "Holds 0: Hold Length changes nothing");
    }
    std::printf(failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
