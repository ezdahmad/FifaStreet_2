// Runs the picture planner against simulated screens and checks that motion is even on each of them.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <map>
#include <random>

#include "app/pacing.h"

using namespace app;

struct Result {
    double worst = 0;      // ms the shown moment of the game is off a steady run
    double per_frame = 0;  // pictures for each game frame
    int gaps = 0, doubles = 0;
    int stride = 1;
    double frame_ms = 0, reserve = 0;
    bool own_only = false;
    double busy = 0;       // part of a game frame the GPU needs for all this, 0 when it draws the game's frames alone
};

static Result Run(double hz, Sync sync, double cpu = 0.8, double gpu = 1.5, double jitter = 0.4, double show = 0.2) {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> noise(0, jitter);
    Pacer pacer;
    const double d = 1000 / hz;
    ScreenClock seen;
    Track(seen, d, 3.3);
    const int n = sync == Sync::VSync ? Multiple(hz) : 0;
    const double P = n ? n * d : 1000 / kGameFps;
    double start = 100;
    std::map<double, double> shown;  // time to moment of the game
    int pictures = 0, between = 0, frames = 3600, from = 1200;
    double first = 0;
    for (int f = 0; f < frames; f++) {
        double now = start + noise(rng);
        for (double t = seen.last + d; t < now; t += d) Track(seen, d, 3.3 + std::round((t - 3.3) / d) * d + noise(rng) * 0.3);
        auto shots = pacer.Plan({now, P, sync, seen, cpu, gpu, show});
        for (auto& s : shots) {
            if (s.rest) continue;
            assert(s.weight > 0 && s.weight <= 1);
            if (f < from) continue;
            if (sync == Sync::VSync) assert(s.show - s.due < d + show && s.show - s.due > show);
            shown[s.show] = (f - 1 + s.weight) * P;
            pictures++;
            between += s.weight < 1;
        }
        if (f == from) first = start;
        start += P + pacer.steer();
    }
    Result r;
    r.stride = pacer.stride();
    r.reserve = pacer.reserve();
    r.own_only = pacer.own_only();
    if (between) r.busy = ((1 + double(between) / (frames - from)) * gpu + double(pictures) / (frames - from) * show) / P;
    r.per_frame = double(pictures) / (frames - from);
    r.frame_ms = (start - first) / (frames - from);
    // steady line through the pictures; a slow drift of the clocks is no judder, so over a second at a time
    std::vector<std::pair<double, double>> v(shown.begin(), shown.end());
    const double step = sync == Sync::VSync ? d * r.stride : P / std::max(1, FreePictures(sync, hz) / r.stride);
    for (size_t i = 1; i < v.size(); i++) {
        double gap = v[i].first - v[i - 1].first;
        if (gap > step * 1.5) r.gaps++;
        if (gap < step * 0.5) r.doubles++;
        r.worst = std::max(r.worst, std::fabs((v[i].second - v[i - 1].second) - gap));
    }
    return r;
}

int main() {
    assert(Multiple(60) == 1 && Multiple(59.94) == 1 && Multiple(119.88) == 2 && Multiple(240) == 4 && Multiple(360) == 6);
    assert(!Multiple(50) && !Multiple(75) && !Multiple(100) && !Multiple(143.856) && !Multiple(144) && !Multiple(165));
    assert(PictureRate(Sync::VSync, 143.86) == 144 && PictureRate(Sync::Variable, 144) == 120 && PictureRate(Sync::Variable, 60) == 60);
    assert(PictureRate(Sync::Variable, 240) == 240 && PictureRate(Sync::Variable, 120) == 120 && PictureRate(Sync::Off, 60) == 120 && PictureRate(Sync::Off, 240) == 240);
    for (double hz : {48., 50., 59.94, 60., 72., 75., 85., 90., 100., 119.88, 120., 143.856, 144., 160., 165., 170., 180., 200., 239.76, 240.}) {
        for (Sync sync : {Sync::VSync, Sync::Variable, Sync::Off}) {
            Result r = Run(hz, sync);
            printf("%7.2f Hz %s: %.2f pictures a frame, every %d, off by up to %.2f ms, %d gaps, %d doubles, game frame %.3f ms, reserve %.1f\n",
                   hz, sync == Sync::VSync ? "vsync" : sync == Sync::Variable ? "vrr  " : "off  ", r.per_frame, r.stride, r.worst, r.gaps,
                   r.doubles, r.frame_ms, r.reserve);
            assert(!r.gaps && !r.doubles && r.stride == 1);
            assert(r.worst < 0.6);
            assert(std::fabs(r.frame_ms * 60 / 1000 - 1) < 0.006);  // full game speed on every screen
            if (sync == Sync::VSync) assert(std::fabs(r.per_frame * 60 / hz - 1) < 0.01);
        }
    }
    // a slow graphics card gets evenly spaced pictures on fewer refreshes
    for (double hz : {144., 165., 240.}) {
        Result r = Run(hz, Sync::VSync, 0.8, 5.5);
        printf("%7.2f Hz slow GPU: every %d, %.2f pictures a frame, off by up to %.2f ms\n", hz, r.stride, r.per_frame, r.worst);
        assert(r.stride > 1 && !r.gaps && !r.doubles && r.worst < 0.6);
    }
    // one that is nearly full, 90% busy, still draws every refresh
    for (double hz : {144., 165., 240.}) {
        const double pictures = hz / 60 + (Multiple(hz) ? 0 : 1);
        Result r = Run(hz, Sync::VSync, 0.8, 0.9 * 1000 / 60 / pictures, 0.4, 0);
        printf("%7.2f Hz busy GPU: every %d, %.2f pictures a frame, off by up to %.2f ms\n", hz, r.stride, r.per_frame, r.worst);
        assert(r.stride == 1 && !r.gaps && !r.doubles && r.worst < 0.6);
    }
    // one that cannot draw a frame twice shows the game's own frames, and no screen gets fewer than those
    for (double hz : {75., 90., 100., 120., 144., 165., 180., 240.}) {
        for (Sync sync : {Sync::VSync, Sync::Variable, Sync::Off}) {
            Result r = Run(hz, sync, 0.8, 9);
            printf("%7.2f Hz far too slow GPU: every %d, %.2f pictures a frame, off by up to %.2f ms\n", hz, r.stride, r.per_frame, r.worst);
            assert(r.per_frame > 0.98 && r.per_frame < 1.02 && !r.busy);
            assert(r.own_only ? r.worst < 1000 / hz : !r.gaps && !r.doubles && r.worst < 0.6);
        }
    }
    // whatever the card and the screen, it is never asked for more than it can draw in time
    for (double hz = 48; hz <= 540; hz += hz < 200 ? 3 : 20) {
        for (Sync sync : {Sync::VSync, Sync::Variable, Sync::Off}) {
            for (double gpu : {0.5, 1., 2., 3., 4., 5., 6., 7., 8., 10., 14.}) {
                for (double show : {0.1, 1., 3.}) {
                    Result r = Run(hz, sync, 0.8, gpu, 0.4, show);
                    if (r.busy >= 0.99 || r.per_frame < std::min(hz / 60, 1.) - 0.02)
                        printf("%.0f Hz, %.1f ms to draw, %.1f to show: %.2f pictures a frame, %.0f%% busy\n", hz, gpu, show, r.per_frame, r.busy * 100);
                    assert(r.busy < 0.99 && r.per_frame > std::min(hz / 60, 1.) - 0.02);
                }
            }
        }
    }
    // one that needs long to put a picture on a large screen: handed over earlier, and counted
    for (double hz : {144., 165., 240.}) {
        Result r = Run(hz, Sync::VSync, 0.8, 2, 0.4, 3.9);
        printf("%7.2f Hz slow to show: every %d, %.2f pictures a frame, off by up to %.2f ms\n", hz, r.stride, r.per_frame, r.worst);
        assert(r.stride > 1 && !r.gaps && !r.doubles && r.worst < 0.6);
    }
    // The clock keeps the screen's rate whatever the refresh signals do: late wake-ups, irregular signals, and a
    // variable refresh screen that answers each picture as it is handed over.
    for (int kind = 0; kind < 3; kind++) {
        std::mt19937 rng(3);
        std::uniform_real_distribution<double> any(0, 1);
        ScreenClock c;
        const double d = 1000 / 143.98;
        double seen = 5, slip = 0, start = 0;
        for (int i = 0; i < 20000; i++) {
            if (kind == 0) seen = 5 + i * d + (any(rng) < 0.1 ? 3 * any(rng) : 0.2 * any(rng));
            if (kind == 1) seen += 3 + 9 * any(rng);
            if (kind == 2) seen = i < 500 ? 5 + i * d : c.last + d - 3;
            const double before = c.last;
            Track(c, d, seen);
            if (i == 5000) start = c.last;
            if (i > 5000) slip += std::remainder(c.last - before, d);
        }
        const double off = slip / (c.last - start);
        printf("signals %d: the clock ran %.3f%% off\n", kind, off * 100);
        assert(std::fabs(off) < 0.002);
        if (kind == 0) assert(std::fabs(std::remainder(c.last - 5, d)) < 0.3);
    }
    // a pause does not upset the frames after it
    Pacer p;
    ScreenClock c{1000 / 144., 0};
    double t = 50;
    for (int i = 0; i < 100; i++, t += 1000 / 60.) p.Plan({t, 1000 / 60., Sync::VSync, c, 1, 1});
    t += 4000;
    auto s = p.Plan({t, 1000 / 60., Sync::VSync, c, 1, 1});
    assert(!s.empty() && s.front().show > t && s.front().show < t + 30);
    puts("Even motion at every refresh rate passed");
}
