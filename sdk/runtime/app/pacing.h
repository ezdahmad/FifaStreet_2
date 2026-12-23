#pragma once
// When pictures go up and which moment of the game each one shows. No Windows or D3D here: tests/pacing.cpp runs it
// against made-up screens. Times are milliseconds on one steady clock.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace app {

inline constexpr double kGameFps = 60;

// The screen as last seen: how long a refresh lasts and when one began. period 0: unknown.
struct ScreenClock {
    double period = 0, last = 0;
    int seen = 0;
};

// Follows the refreshes. A reading can come late, never early, so early ones count for more. Once found, the
// clock moves by no more than 0.01 ms a refresh: a variable refresh screen answers our own pictures, and following
// it freely would make the clock run ahead of the screen's rate.
inline void Track(ScreenClock& c, double period, double seen) {
    if (period <= 0) return;
    if (c.period <= 0 || std::fabs(c.period / period - 1) > 0.001 || seen - c.last > 2000) {
        c = {period, seen, 0};
        return;
    }
    c.period = period;
    double at = c.last + std::round((seen - c.last) / period) * period;
    double off = seen - at;
    off *= off < 0 ? 0.3 : 0.05;
    c.last = at + (++c.seen > 60 ? std::clamp(off, -0.01, 0.01) : off);
}

// Refreshes for each game frame when the screen runs at a multiple of 60 Hz, or within 0.6% of one: 59.94, 60, 119.88,
// 120, 180, 240. The game then follows the screen's own clock. 0 for every other screen.
inline int Multiple(double hz) {
    int n = int(std::lround(hz / kGameFps));
    return n >= 1 && std::fabs(hz / (n * kGameFps) - 1) < 0.006 ? n : 0;
}

enum class Sync { VSync, Variable, Off };

// Pictures for each game frame when they do not wait for a refresh
inline int FreePictures(Sync sync, double hz) {
    return std::clamp(int((hz + 1) / kGameFps), sync == Sync::Variable ? 1 : 2, 8);
}

// A variable refresh screen that is a multiple of 60 Hz shows a picture at every refresh, as fast as it goes. The
// refreshes then come at fixed times, and following them avoids tearing at its limit.
inline Sync Interpolated(Sync sync, double hz) { return sync == Sync::Variable && Multiple(hz) ? Sync::VSync : sync; }

// Pictures a second with interpolation, for the menu
inline int PictureRate(Sync sync, double hz) {
    if (hz <= 0) hz = kGameFps;
    return sync == Sync::VSync ? int(std::lround(hz)) : int(kGameFps) * FreePictures(sync, hz);
}

struct Shot {
    double due = 0;     // hand it over at this time
    double show = 0;    // the refresh it is for
    float weight = 1;   // 0 the frame before, 1 the newest frame
    bool rest = false;  // only shown when no newer frame comes: the newest frame itself
};

struct PaceInput {
    double now = 0;         // the game's frame is complete
    double period = 1000 / kGameFps;
    Sync sync = Sync::VSync;
    ScreenClock screen;
    double cpu = 1;         // recording one picture
    double gpu = 1;         // drawing one picture
    double show = 0;        // putting one on the screen, on the GPU too
};

class Pacer {
public:
    // Pictures for the refreshes this frame covers. Interpolation needs the frame after a moment to show it, so the
    // game is shown a frame and a small reserve late, and that delay stays the same.
    std::vector<Shot> Plan(const PaceInput& in) {
        const double P = in.period;
        const double d = in.screen.period > 0 ? in.screen.period : P;
        const int n = in.sync == Sync::VSync ? Multiple(1000 / d) : 0;
        double expected = arrival_ + P + steer_;
        steer_ = 0;
        if (!running_ || std::fabs(in.now - expected) > P) {
            arrival_ = in.now;
            reserve_ = 0;
            shown_ = std::max(shown_, in.now - P);
        } else {
            arrival_ = expected + (in.now - expected) * 0.05;
        }
        running_ = true;
        Budget(in, d, n);
        const double lead = Lead(d, show_);

        // Handing over early leaves the GPU the time until the refresh.
        const double draw = in.gpu * 1.5 + 0.5 + in.show;
        const double ready = in.cpu + 0.3 + (in.sync == Sync::VSync ? std::max(lead, draw) : draw);
        const double need = std::clamp(in.now - arrival_ + ready, 0.0, P);
        reserve_ += reserve_ == 0 ? need : (need - reserve_) * (need > reserve_ ? 0.25 : 0.01);
        const double begin = arrival_ + reserve_;

        std::vector<Shot> out;
        if (in.sync != Sync::VSync) {
            int count = std::max(1, FreePictures(in.sync, 1000 / d) / stride_);
            for (int i = 0; i < count; i++) {
                double at = begin + i * P / count;
                out.push_back({at, at, float(i + 1) / float(count), false});
            }
            shown_ = out.back().show;
            return out;
        }
        // on a multiple of 60 Hz the refreshes fall at fixed places in a frame, the last on the frame itself
        const double shift = n ? 0.5 * d / P : 0;
        if (n) Steer(begin - 0.5 * d, in.screen, 0);
        if (own_only_) {
            // the refresh nearest to where the frame falls among in-between pictures
            shown_ = Next(in.screen, std::max({begin + P - 0.5 * d, shown_ + 0.5 * d, in.now}));
            out.push_back({shown_ - lead, shown_, 1, false});
            return out;
        }
        const double step = d * stride_;
        double tick = Next(in.screen, std::max(shown_ + step - d * 0.5, in.now));
        for (; tick <= begin + P && out.size() < 16; tick += step) {
            double w = (tick - begin) / P + shift;
            if (n && stride_ > 1) w = std::ceil(w * n / stride_ - 0.01) * stride_ / n;
            w = std::clamp(w, 0.02, 1.0);
            if (w > 0.98) w = 1;
            out.push_back({tick - lead, tick, float(w), false});
            shown_ = tick;
        }
        if (out.empty() || out.back().weight < 1) {
            tick = std::max(tick, Next(in.screen, begin + P));
            out.push_back({tick - lead, tick, 1, true});
        }
        return out;
    }

    // Without interpolation each frame goes up as it comes. On a multiple of 60 Hz it should come between two
    // refreshes, or it would now and then miss one or replace another.
    void Direct(double now, double period, const ScreenClock& screen, Sync sync) {
        double expected = arrival_ + period + steer_;
        steer_ = 0;
        arrival_ = running_ && std::fabs(now - expected) <= period ? expected + (now - expected) * 0.05 : now;
        running_ = true;
        shown_ = now;
        if (sync == Sync::VSync && screen.period > 0 && Multiple(1000 / screen.period))
            Steer(arrival_, screen, 0.4 * screen.period);
    }

    void Shown(double at) { shown_ = std::max(shown_, at); }  // a rest picture went up
    void Stop() { running_ = false; }
    double steer() const { return steer_; }  // how much later the next game frame should start
    int stride() const { return stride_; }
    bool own_only() const { return own_only_; }  // the game's own frames, nothing between them
    double reserve() const { return reserve_; }

    // How long before its refresh a picture is handed over: time enough to put it up, but not done before the
    // refresh ahead of it.
    static double Lead(double d, double show) {
        return std::clamp(1.25 * show + 1, std::min(0.6 * d, 3.5), 0.85 * d + 0.5 * show);
    }

private:
    static double Next(const ScreenClock& c, double after) {
        return c.last + (std::floor((after - c.last) / c.period) + 1) * c.period;
    }

    // move the game's own clock so that `at` falls `want` after a refresh, too slowly to notice
    void Steer(double at, const ScreenClock& c, double want) {
        double off = at - want - c.last;
        off -= std::round(off / c.period) * c.period;
        steer_ = std::clamp(-off * 0.05, -0.1, 0.1);
    }

    // A PC that cannot draw every refresh draws every second or third: evenly spaced beats now and then late.
    // Pictures stay on time until the GPU is about 95% busy, then nearly all of them come late. Never fewer than the
    // game's own frames: those go up alone, without an even beat, only when drawing would hold up the game itself.
    void Budget(const PaceInput& in, double d, int n) {
        cpu_ += (in.cpu - cpu_) * 0.05;
        gpu_ += (in.gpu - gpu_) * 0.05;
        show_ += (in.show - show_) * 0.05;
        if (++frames_ % 60) return;
        const double own = in.sync != Sync::VSync || n ? 1 : 0;  // pictures shown that are the game's frame itself
        const double room = std::min(0.45 * in.period / std::max(cpu_, 0.01),
                                     (0.92 * in.period - gpu_ - own * show_) / std::max(gpu_ + show_, 0.01));
        const int have = own_only_ ? 99 : stride_;
        int best = 1;
        double least = 0;
        bool fits = false;
        for (int s = 1; s <= 16; s++) {
            const double shown = in.sync == Sync::VSync ? in.period / (d * s)
                                                        : double(std::max(1, FreePictures(in.sync, 1000 / d) / s));
            if (n && n % s) continue;
            if (s > 1 && shown < 0.98) break;
            best = s;
            least = shown;
            fits = shown - own <= std::max(0.02, room * (s < have ? 0.8 : 1.0));
            if (fits) break;
        }
        const double load = std::max(least * cpu_ / 0.45, (gpu_ + least * (gpu_ + show_)) / 0.98) / in.period;
        own_only_ = in.sync == Sync::VSync && !fits && load > (own_only_ ? 0.85 : 1);
        stride_ = best;
    }

    bool running_ = false;
    double arrival_ = 0, reserve_ = 0, shown_ = -1e18, steer_ = 0;
    double cpu_ = 1, gpu_ = 1, show_ = 0;
    uint32_t frames_ = 0;
    int stride_ = 1;
    bool own_only_ = false;
};

}  // namespace app
