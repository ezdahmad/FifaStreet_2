// Runs the picture planner against simulated screens and checks that motion is even on each of them.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <functional>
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
    double delay = 0;      // ms from a complete frame to the refresh that shows it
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
    Result r;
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
            if (s.weight == 1) r.delay = std::max(r.delay, s.show - now);
            pictures++;
            between += s.weight < 1;
        }
        if (f == from) first = start;
        start += P + pacer.steer();
    }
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

// The game, the thread that records its pictures and the graphics card, as PresentFrame drives them: what frames of
// this cost do to the game's speed.
struct Cost {
    double gpu = 2, cpu = 0.6, pause = 0;  // drawing a picture, recording one, and what the game stops for by itself
    double hidden = 1;                     // the card takes this much longer than it says
};
struct Play {
    double lost = 0;   // game frames that never came
    double shown = 0;  // pictures a second, the game's own frames among them
    double end = 0;    // the same in the last five seconds
};

static Play Game(double hz, Sync sync, double from, double seconds, const std::function<Cost(double)>& cost) {
    constexpr int kFrames = 3;
    Pacer pacer;
    const double d = 1000 / hz, P = sync == Sync::VSync && Multiple(hz) ? d * Multiple(hz) : 1000 / kGameFps, show = 0.6;
    double done[kFrames] = {}, took[kFrames] = {2, 2, 2};  // when the card finished a frame, and its time for one picture
    double next = 0, free = 0, begin = 0, card = 0, gpu = 2, cpu = 0.6, held = 0, began = -1;
    int until_test = 30, wait = 30, frames = 0;
    Play r;
    for (int f = 0; next < (from + seconds) * 1000; f++) {
        const double t = next / 1000;
        const Cost c = cost(t);
        const double before = begin;
        begin = std::max(next + 5 + c.pause, free);
        gpu += (took[f % kFrames] - gpu) * 0.1;
        int behind = 0;
        for (int k = 1; k < kFrames; k++) behind += done[(f + k) % kFrames] > begin;
        pacer.Spent(P, begin - before, held, behind);
        int between = 0, shown = 0;
        if (begin - before < 40)
            for (const Shot& s : pacer.Plan({begin, P, sync, {d, std::floor(begin / d) * d, 100}, cpu, gpu, show}))
                between += s.weight < 1, shown += !s.rest;
        bool test = false;
        if (between) until_test = wait = 30;
        else if (pacer.measure() && --until_test <= 0) test = true, until_test = wait = std::min(wait * 2, 1800);
        if (test) cpu = std::min(cpu, c.cpu);
        for (int i = 0; i < between; i++) cpu += (std::min(c.cpu, P) - cpu) * 0.05;
        const double recorded = begin + 0.5 + (between + test) * c.cpu;
        card = std::max(card, begin) + c.gpu * c.hidden * (1 + between + test) + show * (1 + between);
        done[f % kFrames] = card;
        took[f % kFrames] = c.gpu;
        free = std::max(recorded, done[(f + 1) % kFrames]);
        held = (between + test) * c.cpu + free - recorded;
        next += P + pacer.steer();
        if (next < recorded - P / 2) next = recorded;
        if (t < from) continue;
        if (began < 0) began = begin;
        else frames++;
        r.shown += shown / seconds;
        if (t >= from + seconds - 5) r.end += shown / 5.0;
    }
    r.lost = (begin - began) / P - frames;
    return r;
}

int main() {
    setbuf(stdout, nullptr);  // a failed check loses no lines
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
            // with nothing to put before it, a frame waits for the card and the next refresh only
            if (r.own_only) assert(r.delay < r.reserve + 1000 / hz);
        }
    }
    for (double hz : {75., 100., 120., 143.98, 165., 180., 240., 300., 360.}) {
        for (Sync sync : {Sync::VSync, Interpolated(Sync::Variable, hz)}) {
            const char* name = sync == Sync::VSync ? "vsync" : "vrr  ";
            const Play calm = Game(hz, sync, 20, 40, [](double) { return Cost{}; });
            assert(calm.lost < 0.1 && calm.shown > 59);
            // a scene three times as heavy begins at once: the pictures give way, not the game
            Play r = Game(hz, sync, 20, 12, [](double t) { return Cost{.gpu = t < 20 ? 2.5 : 7.5}; });
            printf("%7.2f Hz %s heavy at once: %.1f game frames lost, %.0f pictures a second\n", hz, name, r.lost, r.shown);
            assert(r.lost < 4);
            // a card that needs more than it says, as another program uses it
            r = Game(hz, sync, 5, 60, [](double) { return Cost{.gpu = 4, .hidden = 1.4}; });
            printf("%7.2f Hz %s shared card: %.1f lost, %.0f pictures\n", hz, name, r.lost, r.shown);
            assert(r.lost < 4);
            // the game stops to load now and then: no reason for fewer pictures
            for (double pause : {60., 400.}) {
                int last = 0;
                r = Game(hz, sync, 5, 60, [&](double t) {
                    const bool stop = int(t) / 2 != last;
                    last = int(t) / 2;
                    return Cost{.pause = stop ? pause : 0};
                });
                printf("%7.2f Hz %s stops for %.0f ms: %.0f of %.0f pictures\n", hz, name, pause, r.shown, calm.shown);
                assert(r.shown > 0.95 * calm.shown * (1 - pause / 2000) - 2);
            }
            // recording takes long for a moment: the pictures come back
            for (double moment : {0.1, 1.}) {
                r = Game(hz, sync, 20, 120, [&](double t) { return Cost{.gpu = 1.5, .cpu = t > 20 && t < 20 + moment ? 30. : 0.5}; });
                printf("%7.2f Hz %s slow for %.1f s: %.1f lost, %.0f pictures, %.0f in the end\n", hz, name, moment, r.lost, r.shown, r.end);
                assert(r.end > 0.98 * calm.shown);
            }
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
