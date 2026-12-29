// The Direct3D 12 backend on a thread of its own. The title's render thread records each call with what the console
// takes at call time (state changes, resource headers, indices, rects) and goes on; vertex, texture and surface memory
// are read when the draw runs, as the console's GPU reads them after the call returns. The XDK's fences, busy checks
// and locks wait for that.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <smmintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/app.h"
#include "core/diag.h"
#include "core/log.h"
#include "core/health.h"
#include "gpu/backend.h"
#include "gpu/shaders.h"
#include "gpu/texture.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace gpu {

namespace {

// commands handed over at once, so the render thread keeps close behind and a wait is short
constexpr uint32_t kBatchCommands = 64;

// resource headers the render thread reads: common, data, lock, format, size
constexpr uint32_t kHeaderBytes = 20, kHeaderSlot = 32;
constexpr uint32_t kHeaderRing = 1u << 20;  // guest memory for header copies; a copy is renewed after half a ring

enum class WaitFor : uint8_t { ReadBack, Resource, Fence, Flush, Copy, Frame, Count };

enum class Op : uint8_t { State, Draw, Clear, Copy, Present, Sync, RecordLate, Flush, Gamma, ClearReport, GetReport };

struct Cmd {
    Op op;
    uint32_t a = 0, b = 0, c = 0, d = 0;
    float f = 0;
    uint32_t data = 0, size = 0;  // bytes in Batch::bytes
    int32_t vs = -1, ps = -1;     // index in Batch::vs / ps: the shader changed
    Surface s1, s2;
};

struct Batch {
    uint64_t id = 0;
    std::vector<Cmd> cmds;
    std::vector<uint8_t> bytes;
    std::vector<std::shared_ptr<VertexShader>> vs;
    std::vector<std::shared_ptr<PixelShader>> ps;
};

// the plain data in State, around its shader pointers and the resource headers (sent as copies); of the transforms only
// view, projection, texture and world are drawn with
struct Range {
    size_t off, len;
};
size_t At(const State& s, const void* p) { return size_t(static_cast<const uint8_t*>(p) - reinterpret_cast<const uint8_t*>(&s)); }
std::vector<Range> StateRanges() {
    static const State s;
    return {
        {At(s, &s.simple), At(s, &s.textures) - At(s, &s.simple)},
        {At(s, &s.index_buffer), At(s, &s.vs) - At(s, &s.index_buffer)},
        {At(s, &s.vsc), At(s, &s.rt) - At(s, &s.vsc)},
        {At(s, &s.scissor_count), At(s, &s.transforms) - At(s, &s.scissor_count)},
        {At(s, &s.transforms[2]), 2 * sizeof(s.transforms[0])},
        {At(s, &s.transforms[16]), 4 * sizeof(s.transforms[0])},
        {At(s, &s.transforms[256]), sizeof(s.transforms[0])},
        {At(s, &s.material), sizeof(State) - At(s, &s.material)},
    };
}

// equal bytes, 16 at a time: most of the state is compared on every draw
bool Same(const uint8_t* a, const uint8_t* b, size_t n) {
    size_t i = 0;
    __m128i diff = _mm_setzero_si128();
    for (; i + 16 <= n; i += 16)
        diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i)),
                                                _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i))));
    if (!_mm_testz_si128(diff, diff)) return false;
    return i == n || !std::memcmp(a + i, b + i, n - i);
}

using Clock = std::chrono::steady_clock;
uint64_t Ns(Clock::time_point t) { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t).count()); }

class Threaded final : public Backend {
public:
    explicit Threaded(std::unique_ptr<Backend> inner) : inner_(std::move(inner)), ranges_(StateRanges()) {
        ring_ = mem::AllocSystem(kHeaderRing, 64);
        cur_ = NewBatch();
        std::thread([this] { Run(); }).detach();
    }
    ~Threaded() override {
        {
            std::lock_guard lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        std::unique_lock lock(m_);
        // at exit the worker may be gone mid-batch: then the inner backend is left, not freed under it
        if (!done_cv_.wait_for(lock, std::chrono::milliseconds(500), [&] { return exited_; })) (void)inner_.release();
    }

    bool Init(uint32_t width, uint32_t height) override { return inner_->Init(width, height); }

    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override {
        auto t = Clock::now();
        SendState(s);
        Cmd c{Op::Draw};
        c.a = prim;
        c.b = start;
        c.c = count;
        if (indices) {
            c.d = 1;
            c.data = Put(indices, size_t(count) * 2);
        }
        cur_->cmds.push_back(c);
        for (uint32_t tex : s.textures) Use(tex);
        for (uint32_t pal : s.palettes) Use(pal);
        for (const auto& st : s.streams) Use(st.vb);
        Use(s.rt.header);
        Use(s.zs.header);
        Written(s.rt);
        if (cur_->cmds.size() >= kBatchCommands) Submit();
        g_perf_capture_ns += Ns(t);
    }

    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) override {
        auto t = Clock::now();
        SendState(s);
        Cmd c{Op::Clear};
        c.a = count;
        c.b = flags;
        c.c = color;
        c.d = stencil;
        c.f = z;
        if (count && rects) {
            c.data = Put(rects, size_t(count) * 16);
            c.size = count * 16;
        }
        cur_->cmds.push_back(c);
        Use(s.rt.header);
        Use(s.zs.header);
        if (flags & kClearTarget) Written(s.rt);
        g_perf_capture_ns += Ns(t);
    }

    // rects and points are taken now; the copy itself, CPU or GPU, runs in order like the console's
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points) override {
        auto t = Clock::now();
        Cmd c{Op::Copy};
        c.a = count;
        c.b = count && src_rects ? Scratch(kernel::HostPtr(src_rects), count * 16) : 0;
        c.c = count && dst_points ? Scratch(kernel::HostPtr(dst_points), count * 8) : 0;
        c.s1 = src;
        c.s1.header = Header(src.header);
        c.s2 = dst;
        c.s2.header = Header(dst.header);
        cur_->cmds.push_back(c);
        Use(src.header);
        Use(dst.header);
        Written(dst);
        g_perf_capture_ns += Ns(t);
    }

    void Present(const Surface& front) override {
        auto t = Clock::now();
        Cmd c{Op::Present};
        c.s1 = front;
        c.s1.header = Header(front.header);
        cur_->cmds.push_back(c);
        Use(front.header);
        uint64_t id = Submit();
        g_perf_capture_ns += Ns(t);
        if (std::atomic_ref<bool>(app::Get().interp).load()) {
            // the replay reads guest memory as the frame left it: the title waits until it has run
            auto w = Clock::now();
            std::unique_lock lock(m_);
            done_cv_.wait(lock, [&] { return replayed_.load() >= id || exited_; });
            g_perf_wait_kind_ns[size_t(WaitFor::Frame)] += Ns(w);
        } else {
            // the title records one frame while the one before it draws
            Wait(last_present_, WaitFor::Frame, nullptr);
        }
        last_present_ = id;
    }

    void Sync(uint32_t data, uint32_t) override { ReadBack(data, false); }

    void SyncLate(uint32_t data) override {
        if (!inner_->DeliverLate(data)) {
            if (diag::Perf()) LOG_FIRST(16, "render thread: no finished copy of %08X for a NOOVERWRITE lock, reading it back now", data);
            written_.insert(data);
            ReadBack(data, true);
        }
        Cmd c{Op::RecordLate};
        c.a = data;
        cur_->cmds.push_back(c);
    }

    void Flush() override {
        cur_->cmds.push_back(Cmd{Op::Flush});
        Wait(Submit(), WaitFor::Flush, "flush");
    }

    void SetGamma(const uint8_t* ramp) override {
        Cmd c{Op::Gamma};
        c.data = Put(ramp, 768);
        cur_->cmds.push_back(c);
    }

    void ClearReport() override { cur_->cmds.push_back(Cmd{Op::ClearReport}); }
    void GetReport(uint32_t report) override {
        Cmd c{Op::GetReport};
        c.a = report;
        cur_->cmds.push_back(c);
    }

    uint32_t LastReport(uint32_t report) override { return inner_->LastReport(report); }
    void Prepare(const VertexShader& vs) override { inner_->Prepare(vs); }
    void Prepare(const PixelShader& ps) override { inner_->Prepare(ps); }

    uint32_t Fence() override { return uint32_t(cur_->id); }
    bool FencePending(uint32_t fence) override { return fence > done_.load(); }
    void WaitFence(uint32_t fence) override { Wait(fence, WaitFor::Fence, "fence"); }
    bool Busy(uint32_t resource) override {
        auto it = last_use_.find(resource);
        return it != last_use_.end() && it->second > done_.load();
    }
    void WaitResource(uint32_t resource) override {
        auto it = last_use_.find(resource);
        if (it != last_use_.end()) Wait(it->second, WaitFor::Resource, "resource");
    }

private:
    Batch* NewBatch() {
        Batch* b;
        {
            std::lock_guard lock(m_);
            if (free_.empty()) {
                b = new Batch;
            } else {
                b = free_.back();
                free_.pop_back();
            }
        }
        b->id = ++next_id_;
        return b;
    }

    uint32_t Put(const void* p, size_t n) {
        size_t at = (cur_->bytes.size() + 3) & ~size_t(3);
        cur_->bytes.resize(at + n);
        std::memcpy(cur_->bytes.data() + at, p, n);
        return uint32_t(at);
    }

    void ReadBack(uint32_t data, bool late) {
        // only surfaces the GPU wrote since the last read-back hold anything newer than guest memory
        if (!written_.erase(data)) return;
        (late ? g_perf_sync_late : g_perf_sync_block)++;
        if (diag::Perf() && logged_.insert(uint64_t(data) << 1 | (late ? 1 : 0)).second)
            LOGI("render thread: read-back of %08X for %s", data, late ? "a NOOVERWRITE lock without a finished copy" : "a lock / BlockOnResource");
        Cmd c{Op::Sync};
        c.a = data;
        cur_->cmds.push_back(c);
        Wait(Submit(), WaitFor::ReadBack, "read-back");
    }

    // bytes the render thread reads through a guest address, in the header ring
    uint32_t Scratch(const void* p, uint32_t n) {
        uint32_t size = (n + kHeaderSlot - 1) & ~(kHeaderSlot - 1);
        if (ring_pos_ % kHeaderRing + size > kHeaderRing) ring_pos_ += kHeaderRing - ring_pos_ % kHeaderRing;
        uint32_t at = ring_ + uint32_t(ring_pos_ % kHeaderRing);
        ring_pos_ += size;
        std::memcpy(kernel::HostPtr(at), p, n);
        return at;
    }

    // A header as it is now. The console's push buffer takes a texture's format and address, and a surface's or vertex
    // buffer's address, when they are set; the title points the same header elsewhere before the GPU gets there.
    uint32_t Header(uint32_t header) {
        if (!header || !ring_) return header;
        // vertex buffer, index buffer and palette headers are 12 bytes: reading 20 can run off the end of the heap
        const uint32_t type = kernel::R32(header) & 0x70000;  // 0 vertex, 0x10000 index, 0x30000 palette
        uint8_t now[kHeaderBytes] = {};
        std::memcpy(now, kernel::HostPtr(header), type < 0x20000 || type == 0x30000 ? 12 : kHeaderBytes);
        Recent<HeaderCopy>& r = recent_headers_[(header >> 3) & 63];
        HeaderCopy& c = r.key == header ? *r.value : headers_[header];
        r = {header, &c};
        if (c.made && !std::memcmp(c.bytes, now, kHeaderBytes) && ring_pos_ - c.made < kHeaderRing / 2) return c.at;
        c.at = Scratch(now, kHeaderBytes);
        c.made = ring_pos_;
        std::memcpy(c.bytes, now, kHeaderBytes);
        return c.at;
    }

    // a field of the render thread's State, when it differs from what was sent
    void Delta(const void* field, const void* value, size_t n) {
        uint8_t* sent = reinterpret_cast<uint8_t*>(&sent_) + At(sent_, field);
        if (Same(sent, static_cast<const uint8_t*>(value), n)) return;
        std::memcpy(sent, value, n);
        uint32_t head[2] = {uint32_t(At(sent_, field)), uint32_t(n)};
        size_t at = cur_->bytes.size();
        cur_->bytes.resize(at + 8 + n);
        std::memcpy(cur_->bytes.data() + at, head, 8);
        std::memcpy(cur_->bytes.data() + at + 8, value, n);
    }

    // what changed since the last command, in 64 byte pieces
    void SendState(const State& s) {
        const uint8_t* now = reinterpret_cast<const uint8_t*>(&s);
        Cmd c{Op::State};
        size_t first = cur_->bytes.size();
        for (const Range& r : ranges_)
            for (size_t off = r.off, end = r.off + r.len; off < end; off += 64)
                Delta(reinterpret_cast<const uint8_t*>(&sent_) + off, now + off, std::min<size_t>(64, end - off));
        std::array<uint32_t, 4> textures;
        for (size_t i = 0; i < 4; i++) textures[i] = Header(s.textures[i]);
        Delta(&sent_.textures, &textures, sizeof(textures));
        std::array<uint32_t, 4> palettes;
        for (size_t i = 0; i < 4; i++) palettes[i] = Header(s.palettes[i]);
        Delta(&sent_.palettes, &palettes, sizeof(palettes));
        auto streams = s.streams;
        for (auto& st : streams) st.vb = Header(st.vb);
        Delta(&sent_.streams, &streams, sizeof(streams));
        Surface rt = s.rt, zs = s.zs;
        rt.header = Header(rt.header);
        zs.header = Header(zs.header);
        Delta(&sent_.rt, &rt, sizeof(rt));
        Delta(&sent_.zs, &zs, sizeof(zs));
        if (s.vs.get() != sent_.vs.get()) {
            sent_.vs = s.vs;
            c.vs = int32_t(cur_->vs.size());
            cur_->vs.push_back(s.vs);
        }
        if (s.ps.get() != sent_.ps.get()) {
            sent_.ps = s.ps;
            c.ps = int32_t(cur_->ps.size());
            cur_->ps.push_back(s.ps);
        }
        if (cur_->bytes.size() == first && c.vs < 0 && c.ps < 0) return;
        c.data = uint32_t(first);
        c.size = uint32_t(cur_->bytes.size() - first);
        cur_->cmds.push_back(c);
    }

    // resources by guest header: the batch that last read them
    void Use(uint32_t header) {
        if (!header) return;
        Recent<uint64_t>& r = recent_uses_[(header >> 3) & 63];
        if (r.key != header) r = {header, &last_use_[header]};
        *r.value = cur_->id;
    }
    void Written(const Surface& s) {
        if (s.header) written_.insert(mem::VirtualFromPhysical(s.data));
    }

    uint64_t Submit() {
        uint64_t id = cur_->id;
        {
            std::lock_guard lock(m_);
            queue_.push_back(cur_);
        }
        cv_.notify_one();
        cur_ = NewBatch();
        return id;
    }

    void Wait(uint64_t id, WaitFor kind, const char* why) {
        if (!id || done_.load() >= id) return;
        if (id >= cur_->id) id = Submit();
        auto t = Clock::now();
        {
            std::unique_lock lock(m_);
            done_cv_.wait(lock, [&] { return done_.load() >= id; });
        }
        uint64_t ns = Ns(t);
        g_perf_wait_ns += ns;
        g_perf_wait_kind_ns[size_t(kind)] += ns;
        if (why) {
            g_perf_waits++;
            if (diag::Perf()) LOG_FIRST(32, "render thread: the title waited %.2f ms for a %s", ns / 1e6, why);
        }
    }

    void Run() {
        using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
        if (auto set = reinterpret_cast<SetDescription>(
                reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"))))
            set(GetCurrentThread(), L"render");
        // The game waits for this thread, and each picture is due at a set time. Behind another program's work both come late.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        for (;;) {
            Batch* b = nullptr;
            {
                std::unique_lock lock(m_);
                auto ready = [&] { return stop_ || !queue_.empty(); };
                if (shots_.empty()) cv_.wait(lock, ready);
                else cv_.wait_until(lock, When(shots_.front().due - (Free() ? 1.5 : 0)), ready);
                if (!queue_.empty()) {
                    b = queue_.front();
                    queue_.pop_front();
                } else if (stop_) {
                    break;
                }
            }
            if (!b) {
                // without a refresh to hide in, the time itself has to be right
                if (Free()) while (NowMs() < shots_.front().due) std::this_thread::yield();
                ShowDue();
                continue;
            }
            for (const Cmd& c : b->cmds) {
                ShowDue();
                Execute(*b, c);
            }
            uint64_t id = b->id;
            b->cmds.clear();
            b->bytes.clear();
            b->vs.clear();
            b->ps.clear();
            {
                std::lock_guard lock(m_);
                free_.push_back(b);
                done_.store(id);
            }
            done_cv_.notify_all();
        }
        std::lock_guard lock(m_);
        exited_ = true;
        done_cv_.notify_all();
    }

    // what a draw had that the replay moves: vertex shader constants, matrices, pixel shader constants
    static constexpr int kLerpTransforms[] = {2, 3, 16, 17, 18, 19, 256};  // view, projection, texture 0-3, world
    struct DrawSnap : PrevDraw {
        uint64_t sig = 0; uint32_t mesh=0,shader=0;
        std::array<std::array<float, 4>, 16> psc;
    };

    // the same draw in the next frame: its primitive, shaders, texture and vertex data, target
    static uint64_t Sig(const State& s, const Cmd& c) {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        mix(c.a);
        mix(c.b);
        mix(c.c); mix(c.d);
        mix(s.vs_handle);
        mix(s.ps ? s.ps->handle : 0);
        for (uint32_t t : s.textures) mix(t ? kernel::R32(t + 4) : 0);
        // the vertex data address stays out: a third of the draws take vertices the title rewrites each frame elsewhere
        for (int i = 0; i < 4; i++) mix(s.streams[i].stride);
        // the back buffers' memory rotates every swap: the target by its format and size
        mix(uint64_t(s.rt.format) << 32 | s.rt.size);
        return h;
    }

    static void Snap(const State& s, DrawSnap& d) {
        d.vsc = s.vsc;
        for (size_t i = 0; i < std::size(kLerpTransforms); i++) d.tf[i] = s.transforms[size_t(kLerpTransforms[i])];
        d.psc = s.psc;
    }

    static void ApplyDelta(State& st, const uint8_t* data, uint32_t size) {
        uint8_t* s = reinterpret_cast<uint8_t*>(&st);
        for (const uint8_t* p = data; p < data + size;) {
            uint32_t head[2];
            std::memcpy(head, p, 8);
            std::memcpy(s + head[0], p + 8, head[1]);
            p += 8 + head[1];
        }
    }

    // a command of this frame kept for the replay, its bytes and shaders with it
    void LogCommand(const Batch& b, const Cmd& c) {
        Cmd k = c;
        uint32_t n = c.op == Op::State || c.op == Op::Clear ? c.size : c.op == Op::Draw && c.d ? c.c * 2 : 0;
        k.data = uint32_t(log_bytes_.size());
        log_bytes_.insert(log_bytes_.end(), b.bytes.data() + c.data, b.bytes.data() + c.data + n);
        if (c.vs >= 0) {
            k.vs = int32_t(log_vs_.size());
            log_vs_.push_back(b.vs[size_t(c.vs)]);
        }
        if (c.ps >= 0) {
            k.ps = int32_t(log_ps_.size());
            log_ps_.push_back(b.ps[size_t(c.ps)]);
        }
        log_cmds_.push_back(k);
    }

    // the draw of the frame before this one is: same signature near the same place, the closest constants
    // cursor: where the last match put this frame's draws in the frame before, offset from the draw's own index
    const DrawSnap* Match(const DrawSnap& cur, size_t index, ptrdiff_t& offset, std::vector<uint8_t>* used = nullptr) const {
        constexpr ptrdiff_t kBack = 16, kAhead = 32, kNear = 3;
        ptrdiff_t center = ptrdiff_t(index) + offset;
        size_t from = size_t(std::max<ptrdiff_t>(0, center - kBack));
        size_t to = size_t(std::clamp<ptrdiff_t>(center + kAhead, 0, ptrdiff_t(prev_snaps_.size())));
        const DrawSnap* best = nullptr;
        float best_d = 0;
        size_t best_k = 0;
        for (size_t k = from; k < to; k++) {
            const DrawSnap& p = prev_snaps_[k];
            if (p.sig != cur.sig || (used && (*used)[k])) continue;
            float d = 0;
            for (size_t r = 0; r < p.vsc.size(); r++)
                for (int i = 0; i < 4; i++) d += std::fabs(p.vsc[r][i] - cur.vsc[r][i]);
            // away from where the draw order puts it, only an identical draw (nothing to move): a lookalike elsewhere on
            // the screen would pull it halfway there (the editor's selection box matched the tab's, the same sprite,
            // and the in-between pictures showed it between the two)
            if (used) {
                // Fixed-function objects can have identical shader registers but different world matrices.
                for (int t : {0,1,6}) for (int j=0;j<16;j++)
                    d += std::fabs(p.tf[t][j]-cur.tf[t][j]);
                if (!std::isfinite(d)) continue;
            }
            auto distance = std::abs(ptrdiff_t(k) - center);
            if (d > 0 && distance > kNear) continue;
            if (used && best && d == best_d && distance < std::abs(ptrdiff_t(best_k)-center)) best_k=k, best=&p;
            if (!best || d < best_d) {
                best = &p;
                best_d = d;
                best_k = k;
            }
        }
        if (best) {
            if (used) (*used)[best_k]=1;
            if (!used || std::abs(ptrdiff_t(best_k)-center)<=kNear)
                offset = ptrdiff_t(best_k) - ptrdiff_t(index);
        }
        return best;
    }

    // a, t of the way from b
    static void Lerp(float* a, const float* b, size_t n, float t) {
        for (size_t i = 0; i < n; i++)
            if (a[i] != b[i] && std::isfinite(a[i]) && std::isfinite(b[i])) a[i] = t*a[i]+(1-t)*b[i];
    }

    // APT uses vertex constants for both screen placement and atlas coordinates.
    // Keep them together on replay: two pieces of a panel can share a draw
    // signature but sample different regions of the same texture.
    static bool ScreenOverlay(const State& s) {
        if (!s.vs || !s.textures[0]) return false;
        const auto stride = s.streams[0].stride;
        // These are the program hashes cached by the first D3D12 pass.
        // Match the actual projection row, since unused registers can still
        // contain the camera from the pitch behind the menu.
        constexpr std::array<float, 4> affineW{0, 0, 0, 1};
        switch (s.vs->hash) {
            case 0x33da8d14e2e1bd35ull:  // textured APT shapes
            case 0x60b4584a4335679dull:  // APT fills
                return stride == 6 && s.vsc[3] == affineW;
            case 0x1f7a36aeba272405ull:  // shared sprite program
                return stride == 24 && s.vsc[99] == affineW;
            case 0x1309262ae1997b15ull:  // raindrops on the lens (Amsterdam): a new drop would take another one's place
                return stride == 12 && s.vsc[3] == affineW;
            default:
                return false;
        }
    }

    // Barra Beach reuses a yellow banner at several posts. Culling can pair
    // different posts for one frame. Keep the current draw on a large jump.
    static bool BarraBannerJump(const State& s, uint32_t count, const DrawSnap& previous) {
        if (count != 54 || !s.textures[0]) return false;
        TextureDesc t;
        if (!Describe(s.textures[0], t) || t.width != 32 || t.height != 32 || t.format != 0xB ||
            t.data < mem::kContiguousBase || t.data > mem::kContiguousBase + mem::kPhysicalSize - 128 ||
            Hash(kernel::HostPtr(t.data), 128) != 0x0B50F2FC70C0FD95ull) return false;

        for (size_t r = 0; r < s.vsc.size(); ++r)
            for (size_t j = 0; j < 4; ++j)
                if (std::fabs(s.vsc[r][j] - previous.vsc[r][j]) > 25.f) return true;
        return false;
    }

    // the frame's draws again, each t of the way from its match in the frame before
    std::unordered_set<uint32_t> shadowShaders_;
    unsigned shadow_count_=0, camera_draws_=0, extra_draws_=0, camera_cuts_=0, secondary_=0;
    void Replay(float t) {
        // Identify the shared world-to-clip transform by consensus, independent of guest addresses.
        using Camera = std::array<float,16>;
        auto findCamera=[](const std::vector<DrawSnap>& draws,Camera& out) {
            std::unordered_map<std::string,unsigned> counts;
            unsigned best=0;
            for (const auto& d:draws) {
                Camera m; std::memcpy(m.data(),d.vsc.data(),sizeof(m));
                float len=m[12]*m[12]+m[13]*m[13]+m[14]*m[14];
                if (!(len>.96f && len<1.04f) || std::fabs(m[15])<1.f ||
                    !std::all_of(m.begin(),m.end(),[](float v){return std::isfinite(v);})) continue;
                unsigned n=++counts[std::string(reinterpret_cast<const char*>(m.data()),sizeof(m))];
                if (n>best) {best=n;out=m;}
            }
            return best>=12 && best*12>=draws.size();
        };
        Camera current{},prior{},half{};
        bool shared=findCamera(snaps_,current)&&findCamera(prev_snaps_,prior),cut=false;
        if (shared) {
            float dot=0;
            for(int i=12;i<15;++i) dot+=prior[i]*current[i];
            cut=dot<.97f || std::fabs(prior[15]-current[15])>90.f ||
                     std::fabs(prior[3]-current[3])>160.f || std::fabs(prior[7]-current[7])>160.f;
            half=current;
            if (!cut) Lerp(half.data(),prior.data(),16,t);
            else ++camera_cuts_;
        }
        auto isCamera=[&](const DrawSnap& d,int reg) {
            return shared && std::memcmp(&d.vsc[reg],current.data(),sizeof(current))==0;
        };
        // Remove the camera from projected decals before blending. The product of two
        // midpoints differs from the midpoint of the products, especially near the depth plane.
        using Matrix=std::array<double,16>;
        auto invert=[](const Camera& in,Matrix& out) {
            Matrix a{};
            for(int i=0;i<16;i++){a[i]=in[i];out[i]=(i%5==0);}
            for(int k=0;k<4;k++){
                int pivot=k;
                for(int r=k+1;r<4;r++)if(std::fabs(a[r*4+k])>std::fabs(a[pivot*4+k]))pivot=r;
                if(std::fabs(a[pivot*4+k])<1e-8)return false;
                for(int j=0;j<4;j++){std::swap(a[pivot*4+j],a[k*4+j]);std::swap(out[pivot*4+j],out[k*4+j]);}
                double d=a[k*4+k];
                for(int j=0;j<4;j++){a[k*4+j]/=d;out[k*4+j]/=d;}
                for(int r=0;r<4;r++)if(r!=k){
                    double s=a[r*4+k];
                    for(int j=0;j<4;j++){a[r*4+j]-=s*a[k*4+j];out[r*4+j]-=s*out[k*4+j];}
                }
            }
            return true;
        };
        auto mul=[](const auto& a,const auto& b){
            Matrix m{};
            for(int r=0;r<4;r++)for(int k=0;k<4;k++)for(int j=0;j<4;j++)m[4*r+j]+=double(a[4*r+k])*b[4*k+j];
            return m;
        };
        Matrix invCur{},invPrior{};
        bool projectionOK=shared&&invert(current,invCur)&&invert(prior,invPrior);
        auto ground=[&](const DrawSnap& d,const Matrix& inv,Matrix& m){
            // Require the shadow skeleton layout as well as a projected plane.
            // A previous draw can leave a valid-looking but unused matrix at register 164.
            if (d.vsc[169][0]!=1.f || d.vsc[169][1]!=2.f || d.vsc[169][2]!=3.f || d.vsc[169][3]!=4.f) return false;
            Camera part;std::memcpy(part.data(),&d.vsc[164],sizeof(part));
            m=mul(inv,part);
            // Require a horizontal, affine, flattened shadow at the observed court height.
            if(!std::all_of(m.begin(),m.end(),[](double v){return std::isfinite(v);}))return false;
            return std::fabs(m[4])+std::fabs(m[5])+std::fabs(m[6])<0.003 &&
               std::fabs(m[7]-.09)<.15 && std::fabs(m[15]-1)<.002 &&
               std::fabs(m[12])+std::fabs(m[13])+std::fabs(m[14])<.001 &&
               std::fabs(m[0]*m[10]-m[2]*m[8])>.1;
        };

        auto projected=[&](const DrawSnap& d,const Matrix& inv,Matrix& plane){
            if(!d.shader || d.vsc[3][3]!=1 || d.vsc[163][3]!=1) return false;
            if(ground(d,inv,plane)) {
                if(shadowShaders_.insert(d.shader).second) LOGI("V7 identified shadow shader %x",d.shader);
                return true;
            }
            if(!shadowShaders_.count(d.shader)) return false;
            Camera p;std::memcpy(p.data(),&d.vsc[164],sizeof(p));
            plane=mul(inv,p);
            return std::all_of(plane.begin(),plane.end(),[](double k){return std::isfinite(k);}) &&
                   std::fabs(plane[15]-1)<.15 && std::fabs(plane[7])<25 &&
                   std::fabs(plane[4])+std::fabs(plane[5])+std::fabs(plane[6])<.25;
        };

        State rs = frame_start_;
        size_t di = 0, matched = 0;
        ptrdiff_t offset = 0;
        // Unique draws can move outside the local match window as geometry is culled.
        std::unordered_map<uint64_t,size_t> unique;
        std::unordered_set<uint64_t> fresh, duplicates;
        for (size_t k=0;matches_.empty() && k<prev_snaps_.size();++k) {
            auto r=unique.emplace(prev_snaps_[k].sig,k);
            if (!r.second) r.first->second=size_t(-1);
        }
        if (matches_.empty()) for (auto& x:snaps_) if (!fresh.insert(x.sig).second) duplicates.insert(x.sig);
        DrawSnap saved;
        std::vector<uint8_t> used(prev_snaps_.size());
        for (const Cmd& c : log_cmds_) {
            const uint8_t* data = log_bytes_.data() + c.data;
            switch (c.op) {
                case Op::State:
                    ApplyDelta(rs, data, c.size);
                    if (c.vs >= 0) rs.vs = log_vs_[size_t(c.vs)];
                    if (c.ps >= 0) rs.ps = log_ps_[size_t(c.ps)];
                    break;
                case Op::Draw: {
                    // every picture of this frame uses the same matches
                    const bool known = di < matches_.size();
                    const DrawSnap* prev = known ? matches_[di] : di < snaps_.size() ? Match(snaps_[di], di, offset, &used) : nullptr;
                    if (!known && !prev && di<snaps_.size()) {
                        auto& x=snaps_[di];
                        auto it=unique.find(x.sig);
                        if (it!=unique.end() && it->second<used.size() && !used[it->second] && !duplicates.count(x.sig)) {
                            const auto& prior=prev_snaps_[it->second];
                            // Require the same physical mesh for matches outside the local window.
                            if (x.mesh && x.mesh==prior.mesh) {prev=&prior;used[it->second]=1;}
                        }
                    }
                    if (!known) matches_.push_back(prev);
                    if (prev && BarraBannerJump(rs, c.c, *prev)) prev = nullptr;
                    // Match first to preserve the cursor for subsequent world draws.
                    const bool overlay = ScreenOverlay(rs);
                    // After a camera cut nothing stands where it stood: all of it is the new view already, not the
                    // players halfway from their places in the old one.
                    if (overlay || cut) prev = nullptr;
                    const bool spatial = !overlay && di < snaps_.size();
                    const bool world=spatial && isCamera(snaps_[di],0);
                    const bool second=spatial && isCamera(snaps_[di],96);
                    Matrix plane{},last{};
                    const bool shadow=projectionOK && !world && spatial && projected(snaps_[di],invCur,plane);
                    const bool paired=shadow && prev && prev->mesh==snaps_[di].mesh && prev->shader==snaps_[di].shader && half!=current && projected(*prev,invPrior,last) &&
                         std::fabs(last[3]-plane[3])<40 && std::fabs(last[11]-plane[11])<40;
                    const bool adjust=world || second || prev || shadow;
                    if (world) {++camera_draws_; if(!prev) ++extra_draws_;}
                    if (second) ++secondary_;
                    di++;
                    uint32_t counting = rs.simple[kMCountEnable >> 2];
                    rs.simple[kMCountEnable >> 2] = 0;  // the title's visibility tests count its own frame only
                    if (adjust) Snap(rs,saved);
                    if (prev) ++matched;
                    if (prev && !world && (!shadow || paired)) {
                        Lerp(&rs.vsc[0][0], &prev->vsc[0][0], rs.vsc.size() * 4, t);
                        for (int i : {0,1,6})
                            Lerp(rs.transforms[size_t(kLerpTransforms[i])].data(), prev->tf[i].data(), 16, t);
                        // Keep current-frame pixel constants and texture matrices.
                    }
                    // motion vectors of the in-between picture: against the frame before, as shown before it
                    // Static world draws use one camera, even if culling changed the command order.
                    if (world) std::memcpy(&rs.vsc[0],half.data(),sizeof(half));
                    if (second) std::memcpy(&rs.vsc[96],half.data(),sizeof(half));

                    if (shadow) {
                        if (paired) for(int j=0;j<16;j++) plane[j]=plane[j]*t+last[j]*(1-t);
                        // Preserve the title's projective fourth row. Flatten relative to W.
                        for(int j=0;j<4;j++) plane[4+j]=.09*plane[12+j];
                        auto m=mul(half,plane);
                        for(int j=0;j<4;++j)m[8+j]-=.00018*m[12+j];
                        for(int j=0;j<16;++j)rs.vsc[164+j/4][j%4]=float(m[j]);
                        ++shadow_count_;
                    }

                    rs.prev = prev;
                    inner_->Draw(rs, c.a, c.b, c.c, c.d ? data : nullptr);
                    rs.prev = nullptr;
                    if (adjust) {
                        rs.vsc = saved.vsc;
                        for (size_t i = 0; i < std::size(kLerpTransforms); i++)
                            rs.transforms[size_t(kLerpTransforms[i])] = saved.tf[i];
                        rs.psc = saved.psc;
                    }
                    rs.simple[kMCountEnable >> 2] = counting;
                    break;
                }
                case Op::Clear: inner_->Clear(rs, c.a, c.size ? data : nullptr, c.b, c.c, c.f, c.d); break;
                case Op::Copy: inner_->Copy(c.s1, c.s2, c.a, c.b, c.c); break;
                default: break;
            }
        }
        stat_draws_ += uint32_t(di);
        stat_matched_ += uint32_t(matched);
    }

    // the presented surface is drawn, cleared or copied to by this frame's commands; else the picture reached it some
    // other way (written by the CPU, a read-back put back) and a replay would show what the surface held before: the
    // character editor's tattoo pages showed the skin colour page from earlier in the in-between pictures
    bool FrameDrawsTo(const Surface& front) const {
        State rs = frame_start_;
        for (const Cmd& c : log_cmds_) {
            if (c.op == Op::State) ApplyDelta(rs, log_bytes_.data() + c.data, c.size);
            else if ((c.op == Op::Draw || c.op == Op::Clear) && rs.rt.data == front.data) return true;
            else if (c.op == Op::Copy && c.s2.data == front.data) return true;
        }
        return false;
    }

    void EndFrameLog() {
        normal_offset_ = 0;
        prev_parts_.swap(cur_parts_);
        cur_parts_.clear();
        prev_snaps_.swap(snaps_);
        snaps_.clear();
        log_cmds_.clear();
        log_bytes_.clear();
        log_vs_.clear();
        log_ps_.clear();
        frame_open_ = false;
    }

    void SignalReplayed(uint64_t id) {
        {
            std::lock_guard lock(m_);
            replayed_.store(id);
        }
        done_cv_.notify_all();
    }

    static double NowMs() { return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count(); }
    static Clock::time_point When(double ms) {
        return Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(ms)));
    }
    static app::Sync SyncNow() {
        app::Sync sync = app::SyncOf(app::Get());
        return app::Get().interp ? app::Interpolated(sync, app::RefreshHz()) : sync;
    }
    static bool Free() { return SyncNow() != app::Sync::VSync; }

    // pictures whose time has come go up, also between two draws of the next frame
    void ShowDue() {
        if (shots_.empty()) return;
        const double now = NowMs();
        if (shots_.front().due > now) return;
        // behind: the newest one due
        while (shots_.size() > 1 && shots_[1].due <= now) {
            inner_->DropPicture(shots_.front().picture);
            shots_.pop_front();
            ++health::skipped;
        }
        const Shown s = shots_.front();
        shots_.pop_front();
        if (s.rest) pacer_.Shown(s.show);
        inner_->ShowPicture(s.picture);
        inner_->DropPicture(s.picture);
        auto delay = uint32_t(std::max(0.0, (now - s.due) * 1000));
        if (delay > health::max_overshoot_us.load()) health::max_overshoot_us = delay;
        ++health::pictures;
#ifdef FS2_STABILITY_TESTS
        static FILE* out = std::getenv("FS2_TEST_CADENCE") ? _wfopen((app::ExeDir() / "shots.tsv").c_str(), L"w") : nullptr;
        if (out) {
            fprintf(out, "%.4f\t%.4f\t%.4f\t%.5f\t%d\n", s.due, s.show, now, s.moment, int(s.rest));
            fflush(out);
        }
#endif
    }
    void DropShots(bool rest_only) {
        for (auto it = shots_.begin(); it != shots_.end();) {
            if (rest_only && !it->rest) { ++it; continue; }
            inner_->DropPicture(it->picture);
            it = shots_.erase(it);
        }
    }

    // A picture `weight` of the way from the frame before to this one, and how long recording it took. False when there
    // is no room for it.
    bool MakePicture(float weight, const Surface& front, int& picture, double& ms) {
        const auto from = Clock::now();
        if (!inner_->BeginReplay(weight)) return false;
        Replay(weight);
        picture = inner_->EndReplay(front);
        ms = std::chrono::duration<double, std::milli>(Clock::now() - from).count();
        held_ms_ += ms;
        return true;
    }

    // The game's frame is complete. With interpolation, pictures between the frame before and this one are drawn for
    // each refresh it covers, and ShowDue puts them up. Otherwise the frame goes up now.
    void PresentFrame(const Batch& b, const Cmd& c) {
        auto now = Clock::now();
        double since = last_present_at_.time_since_epoch().count() ? std::chrono::duration<double, std::milli>(now - last_present_at_).count() : 0;
        last_present_at_ = now;
        // A loading pause must not skew the next several interpolation deadlines.
        if (since > 8 && since < 40) period_ms_ += (since - period_ms_) * 0.1;
        const double fixed = app::GamePeriod();
        const double target_ms = fixed > 0 ? fixed : period_ms_;
        ++health::frames;
        if (since > target_ms * 1.5) ++health::late;
        auto gap = uint32_t(std::clamp(since * 1000, 0.0, 4.0e9));
        if (gap > health::max_gap_us) health::max_gap_us = gap;
        if (health::frames % 600 == 0)
            LOGR("pacing: total %u frames, %u interpolated, %u late, max gap %u us, max overshoot %u us, %u pictures, %u skipped, "
                 "%.2f Hz, every %d (0: the game's own), reserve %.1f ms, picture %.2f ms CPU %.2f ms GPU, %.2f ms to show, "
                 "%u frames had no time for one between",
                 health::frames.load(), health::interpolated.load(), health::late.load(),
                 health::max_gap_us.load(), health::max_overshoot_us.load(), health::pictures.load(), health::skipped.load(),
                 app::RefreshHz(), pacer_.own_only() ? 0 : pacer_.stride(), pacer_.reserve(), replay_ms_, inner_->GpuMs(), inner_->ShowMs(), bare_);
        pacer_.Spent(target_ms, since, held_ms_ + inner_->WaitedMs(), inner_->Behind());
        held_ms_ = 0;
        const app::Sync sync = SyncNow();
        const app::ScreenClock screen = app::Screen(sync == app::Sync::VSync &&
                                                    (app::Get().interp || app::Multiple(app::RefreshHz())));
        bool steady = since > 8 && since < 40 && period_ms_ > 8 && period_ms_ < 40;
        // one refresh for each game frame: nothing goes between
        const bool between = screen.period > 0 && !(sync == app::Sync::VSync && app::Multiple(1000 / screen.period) == 1);
        bool drawn = app::Get().interp && frame_open_ && FrameDrawsTo(c.s1);
        if (app::Get().interp && frame_open_ && !drawn) LOG_FIRST(4, "interp: the frame is not drawn to the surface it shows, no in-between picture");
        if (drawn && between && steady && !prev_snaps_.empty() && inner_->HoldFrame(c.s1)) {
            auto plan = pacer_.Plan({NowMs(), target_ms, sync, screen, replay_ms_, std::min(inner_->GpuMs(), target_ms),
                                     std::min(inner_->ShowMs(), target_ms)});
            DropShots(true);
            matches_.clear();
            int picture = -1;
            double ms = 0;
            if (pacer_.over()) ++bare_;
            if (plan.empty() || plan.front().weight < 1) {
                test_in_ = test_wait_ = 30;
                for (const app::Shot& shot : plan) {
                    if (shot.weight >= 1) continue;
                    ShowDue();
                    if (!MakePicture(shot.weight, c.s1, picture, ms)) break;
                    Queue(shot, picture);
                    replay_ms_ += (std::min(ms, target_ms) - replay_ms_) * 0.05;  // one held up by something else counts little
                }
            } else if (pacer_.measure() && --test_in_ <= 0) {
                // One that nobody sees, to notice when a slow moment is over. While they stay slow it waits longer each time.
                test_in_ = test_wait_ = std::min(test_wait_ * 2, 1800);
                if (MakePicture(0.5f, c.s1, picture, ms)) {
                    inner_->DropPicture(picture);
                    replay_ms_ = std::min(replay_ms_, ms);
                }
            }
            SignalReplayed(b.id);
            int held = inner_->KeepHeld();
            if (!plan.empty() && plan.back().weight >= 1) Queue(plan.back(), held);
            else inner_->DropPicture(held);
            inner_->EndFrame();
            interp_count_++;
            ++health::interpolated;
        } else {
            DropShots(false);
            inner_->Present(c.s1);
            pacer_.Direct(NowMs(), target_ms, screen, sync);
            ++health::pictures;
            SignalReplayed(b.id);
        }
        if (fixed > 0) app::SteerGame(pacer_.steer());
        frame_count_++;
        if (diag::Perf() && std::chrono::duration<double>(now - interp_log_at_).count() >= 1.0) {
            LOGI("V7 projected: %u",shadow_count_);shadow_count_=0;
            LOGI("V7 camera: %u world, %u unmatched corrected, %u secondary, %u cuts",camera_draws_,extra_draws_,secondary_,camera_cuts_);
            camera_draws_=extra_draws_=secondary_=camera_cuts_=0;
            LOGI("interp-test: %u game frames, %u interpolated, period %.2f ms, %u of %u draws matched", frame_count_,
                 interp_count_, period_ms_, stat_matched_, stat_draws_);
            frame_count_ = interp_count_ = stat_matched_ = stat_draws_ = 0;
            if (part_total_) {
                LOGI("interp: same as the draw at that index the frame before, of %u: prim/start/count %u, shaders %u, "
                     "textures %u, vertex data %u, strides %u, target %u", part_total_, part_same_[0], part_same_[1],
                     part_same_[2], part_same_[3], part_same_[4], part_same_[5]);
                part_same_ = {};
                part_total_ = 0;
            }
            interp_log_at_ = now;
        }
        EndFrameLog();
    }

    void Execute(const Batch& b, const Cmd& c) {
        const uint8_t* data = b.bytes.data() + c.data;
        bool interp = app::Get().interp;
        bool upscale = app::Get().upscaler != "off" && !app::Get().upscaler.empty();
        if (interp && c.op != Op::Present) {
            if (!frame_open_) {
                frame_start_ = state_;
                frame_open_ = true;
            }
            if (c.op == Op::State || c.op == Op::Draw || c.op == Op::Clear || c.op == Op::Copy) LogCommand(b, c);
        }
        switch (c.op) {
            case Op::State: {
                uint8_t* s = reinterpret_cast<uint8_t*>(&state_);
                for (const uint8_t* p = data; p < data + c.size;) {
                    uint32_t head[2];
                    std::memcpy(head, p, 8);
                    std::memcpy(s + head[0], p + 8, head[1]);
                    p += 8 + head[1];
                }
                if (c.vs >= 0) state_.vs = b.vs[size_t(c.vs)];
                if (c.ps >= 0) state_.ps = b.ps[size_t(c.ps)];
                break;
            }
            case Op::Draw:
                if (interp || upscale) {
                    DrawSnap& d = snaps_.emplace_back();
                    d.sig = Sig(state_, c); d.draw_index = snaps_.size()-1; d.shader=state_.vs_handle; d.mesh=state_.streams[0].vb ? kernel::R32(state_.streams[0].vb+4) : 0;
                    Snap(state_, d);
                    // under temporal anti-aliasing the match a frame before gives the motion vectors
                    if (upscale) state_.prev = Match(d, snaps_.size() - 1, normal_offset_);
                    static const bool sigdebug = std::getenv("FS2_SIGDEBUG") != nullptr;
                    if (sigdebug) {
                        std::array<uint64_t, 6> parts{};
                        parts[0] = uint64_t(c.a) << 48 ^ uint64_t(c.b) << 24 ^ c.c;
                        parts[1] = uint64_t(state_.vs_handle) << 32 ^ (state_.ps ? state_.ps->handle : 0);
                        for (uint32_t t : state_.textures) parts[2] = parts[2] * 31 + (t ? kernel::R32(t + 4) : 0);
                        for (int i = 0; i < 4; i++) parts[3] = parts[3] * 31 + (state_.streams[i].vb ? kernel::R32(state_.streams[i].vb + 4) : 0);
                        for (int i = 0; i < 4; i++) parts[4] = parts[4] * 31 + state_.streams[i].stride;
                        parts[5] = uint64_t(state_.rt.format) << 32 | state_.rt.size;
                        size_t i = cur_parts_.size();
                        cur_parts_.push_back(parts);
                        if (i < prev_parts_.size())
                            for (int k = 0; k < 6; k++) part_same_[k] += prev_parts_[i][k] == parts[k];
                        part_total_++;
                    }
                }
                inner_->Draw(state_, c.a, c.b, c.c, c.d ? data : nullptr);
                state_.prev = nullptr;
                break;
            case Op::Clear: inner_->Clear(state_, c.a, c.size ? data : nullptr, c.b, c.c, c.f, c.d); break;
            case Op::Copy: inner_->Copy(c.s1, c.s2, c.a, c.b, c.c); break;
            case Op::Present: PresentFrame(b, c); break;
            case Op::Sync: inner_->Sync(c.a, 0); break;
            case Op::RecordLate: inner_->RecordLate(c.a); break;
            case Op::Flush: inner_->Flush(); break;
            case Op::Gamma: inner_->SetGamma(data); break;
            case Op::ClearReport: inner_->ClearReport(); break;
            case Op::GetReport: inner_->GetReport(c.a); break;
        }
    }

    std::unique_ptr<Backend> inner_;
    std::vector<Range> ranges_;

    // frame interpolation, on the render thread
    std::vector<DrawSnap> snaps_, prev_snaps_;
    std::vector<Cmd> log_cmds_;
    std::vector<uint8_t> log_bytes_;
    std::vector<std::shared_ptr<VertexShader>> log_vs_;
    std::vector<std::shared_ptr<PixelShader>> log_ps_;
    State frame_start_;
    bool frame_open_ = false;
    Clock::time_point last_present_at_{};
    double period_ms_ = 1000.0 / 60;
    struct Shown {
        double due, show;
        int picture;
        bool rest;
        double moment;  // the game frame it shows, with its fraction
    };
    std::deque<Shown> shots_;  // in the order they go up
    app::Pacer pacer_;
    double replay_ms_ = 1;     // the CPU's time for one
    double held_ms_ = 0;       // the CPU's time for all since the frame before
    int test_in_ = 30, test_wait_ = 30;  // frames until one is drawn only to measure it
    uint32_t bare_ = 0;        // frames that went without, too much was drawn already
    std::vector<const DrawSnap*> matches_;  // this frame's draws in the frame before
    void Queue(const app::Shot& s, int picture) {
        if (picture >= 0) shots_.push_back({s.due, s.show, picture, s.rest, health::frames.load() - 1 + double(s.weight)});
    }
    ptrdiff_t normal_offset_ = 0;  // Match's offset for the frame's own draws (motion vectors)
    std::atomic<uint64_t> replayed_{0};
    uint32_t frame_count_ = 0, interp_count_ = 0, stat_draws_ = 0, stat_matched_ = 0;
    std::vector<std::array<uint64_t, 6>> cur_parts_, prev_parts_;  // FS2_SIGDEBUG
    std::array<uint32_t, 6> part_same_{};
    uint32_t part_total_ = 0;
    Clock::time_point interp_log_at_{};

    // the title's thread
    struct HeaderCopy {
        uint32_t at = 0;
        uint64_t made = 0;  // ring_pos_ after it was written
        uint8_t bytes[kHeaderBytes];
    };
    std::unordered_map<uint32_t, HeaderCopy> headers_;
    // the last few lookups, in front of the maps (their elements stay put)
    template <typename T>
    struct Recent {
        uint32_t key = 0;
        T* value = nullptr;
    };
    std::array<Recent<HeaderCopy>, 64> recent_headers_{};
    std::array<Recent<uint64_t>, 64> recent_uses_{};
    uint32_t ring_ = 0;
    uint64_t ring_pos_ = 0;
    Batch* cur_ = nullptr;
    State sent_;  // the state as the render thread will have it
    std::unordered_map<uint32_t, uint64_t> last_use_;
    std::unordered_set<uint32_t> written_;  // surfaces drawn since their last read-back, by data address
    std::unordered_set<uint64_t> logged_;   // perf diagnostic: read-backs named once, by address and kind
    uint64_t next_id_ = 0, last_present_ = 0;

    // the render thread
    State state_;

    std::mutex m_;
    std::condition_variable cv_, done_cv_;
    std::deque<Batch*> queue_;
    std::vector<Batch*> free_;
    std::atomic<uint64_t> done_{0};
    bool stop_ = false, exited_ = false;
};

}  // namespace

std::unique_ptr<Backend> CreateThreadedBackend(std::unique_ptr<Backend> inner) { return std::make_unique<Threaded>(std::move(inner)); }

}  // namespace gpu
