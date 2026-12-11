// frames_check: a Real Frames hand crank shows only real frames.
//
//   frames_check PLAIN.rgb CRANK.rgb W H [--ends-between A B]
//
// --ends-between: True Speed. The crank gets to the clip's last frame at an
// output frame from A to B (early: the footage runs out before the edit
// does) and holds it from there on.
//
// PLAIN is the clip passed through untouched, CRANK the crank's frames (with
// the brightness left alone and no blur). Every CRANK frame must be exactly
// one of the clip's own frames, near where it belongs, and the crank must
// really have moved things about: some frames shown twice, some skipped.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: frames_check PLAIN.rgb CRANK.rgb W H [--ends-between A B]\n");
        return 2;
    }
    const size_t fb = size_t(std::atoi(argv[3])) * size_t(std::atoi(argv[4])) * 3;
    auto load = [&](const char* path) {
        std::vector<unsigned char> d;
        FILE* f = std::fopen(path, "rb");
        if (!f) return d;
        std::fseek(f, 0, SEEK_END);
        d.resize(size_t(std::ftell(f)));
        std::fseek(f, 0, SEEK_SET);
        if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
        std::fclose(f);
        return d;
    };
    const std::vector<unsigned char> plain = load(argv[1]), crank = load(argv[2]);
    if (plain.empty() || crank.empty() || plain.size() % fb || crank.size() % fb) {
        std::printf("FAIL  couldn't read the two clips\n");
        return 1;
    }
    const int np = int(plain.size() / fb), nc = int(crank.size() / fb);
    int endA = -1, endB = -1;
    for (int i = 5; i + 2 < argc; ++i)
        if (!std::strcmp(argv[i], "--ends-between")) {
            endA = std::atoi(argv[i + 1]);
            endB = std::atoi(argv[i + 2]);
        }
    int matched = 0, repeats = 0, skips = 0, prevSource = -1000, reachedEnd = -1;
    bool heldEnd = true;
    bool real = true, forward = true;
    for (int i = 0; i < nc; ++i) {
        int found = -1;
        for (int j = 0; j < np && found < 0; ++j)
            if (std::memcmp(&crank[size_t(i) * fb], &plain[size_t(j) * fb], fb) == 0) found = j;
        if (found < 0) {
            real = false;
            std::printf("      frame %d is not one of the clip's frames\n", i);
            continue;
        }
        ++matched;
        if (found == np - 1 && reachedEnd < 0) reachedEnd = i;
        if (reachedEnd >= 0 && found != np - 1) heldEnd = false;
        if (prevSource > -1000) {
            if (found == prevSource) ++repeats;
            if (found > prevSource + 1) ++skips;
            if (found < prevSource) forward = false;
        }
        prevSource = found;
    }
    std::printf("      %d of %d frames are the clip's own; %d shown twice, %d skips\n", matched, nc, repeats, skips);
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };
    check(real, "every frame is a real frame of the clip");
    check(forward, "time only runs forward");
    check(repeats > 0 && skips > 0, "the crank moves things about: frames shown twice and skipped");
    if (endA >= 0) {
        std::printf("      the clip's last frame is reached at output frame %d (of %d)\n", reachedEnd, nc);
        check(reachedEnd >= endA && reachedEnd <= endB, "True Speed: gets through the footage early, by the camera's speed");
        check(heldEnd, "True Speed: past the end of the footage, its last frame holds");
    }
    return failures ? 1 : 0;
}
