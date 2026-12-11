// follow_check: Shutter Sync follows the flash or the crank.
//
//   follow_check LOG LENGTH AMOUNT [--both-ways] [--grows] [--fixed]
//
// LOG is the FILMEXPOSURE_LOG trace of a render (Streak Jitter 0), LENGTH the
// Streak Length set (percent of the frame height), AMOUNT the Follow Amount.
// On every frame the streaks must be LENGTH times 2^(AMOUNT x the stops
// followed), up to the whole frame.
//   --both-ways  the followed stops go both above and below 0 (a crank:
//                some frames slow and long, some fast and short)
//   --grows      the streaks end longer than they start (a run-out flash)
//   --fixed      nothing is followed: the streaks stay as set
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: follow_check LOG LENGTH AMOUNT [--both-ways] [--grows] [--fixed]\n");
        return 2;
    }
    const double base = std::atof(argv[2]) / 100.0, amount = std::atof(argv[3]);
    bool bothWays = false, grows = false, fixed = false;
    for (int i = 4; i < argc; ++i) {
        bothWays = bothWays || !std::strcmp(argv[i], "--both-ways");
        grows = grows || !std::strcmp(argv[i], "--grows");
        fixed = fixed || !std::strcmp(argv[i], "--fixed");
    }
    FILE* f = std::fopen(argv[1], "r");
    if (!f) {
        std::printf("FAIL  couldn't read %s\n", argv[1]);
        return 1;
    }
    struct Row { double t, streak, follow; };
    std::vector<Row> rows;
    char line[1024];
    while (std::fgets(line, sizeof line, f)) {
        if (std::strncmp(line, "FFLOG", 5)) continue;
        const char *pt = std::strstr(line, " t="), *ps = std::strstr(line, " streak="), *pf = std::strstr(line, " follow=");
        if (!pt || !ps || !pf) continue;
        rows.push_back({std::atof(pt + 3), std::atof(ps + 8), std::atof(pf + 8)});
    }
    std::fclose(f);
    if (rows.empty()) {
        std::printf("FAIL  no frames in the trace\n");
        return 1;
    }
    bool matches = true, finite = true;
    double lo = 1e9, hi = -1e9, shortest = 1e9, longest = 0;
    for (const Row& r : rows) {
        finite = finite && std::isfinite(r.streak) && std::isfinite(r.follow);
        const double want = std::min(base * std::exp2(amount * r.follow), 1.0);
        if (std::fabs(r.streak - want) > 2e-3 + 1e-3 * want) {
            matches = false;
            std::printf("      frame %.0f: streaks %.4f of the frame, want %.4f (%+.2f stops)\n", r.t, r.streak, want, r.follow);
        }
        lo = std::min(lo, r.follow);
        hi = std::max(hi, r.follow);
        shortest = std::min(shortest, r.streak);
        longest = std::max(longest, r.streak);
    }
    std::printf("      %zu frames: followed %+.2f to %+.2f stops, streaks %.0f%% to %.0f%% of the frame\n", rows.size(), lo,
                hi, 100 * shortest, 100 * longest);
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };
    check(finite, "no frame's streaks are not a number");
    check(matches, "streaks double with each stop followed (halve with each stop darker), up to the whole frame");
    if (bothWays) check(lo < -0.1 && hi > 0.3, "followed both ways: longer on slow frames, shorter on fast ones");
    if (grows) check(rows.back().streak > rows.front().streak + 0.05, "the streaks grow into the flash");
    if (fixed) check(lo == 0.0 && hi == 0.0, "following nothing: the streaks stay as set");
    return failures ? 1 : 0;
}
