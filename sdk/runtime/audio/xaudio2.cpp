// mixer output through XAudio2
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xaudio2.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "app/app.h"
#include "audio/audio.h"
#include "core/log.h"

namespace audio {

namespace {

constexpr uint32_t kFrames = kRate / 100;  // a block, 10 ms
constexpr uint32_t kMinQueued = 3;
constexpr uint32_t kMaxQueued = 10;
// one slot more than can be queued, so the one rendered is never one XAudio2 still reads
constexpr uint32_t kSlots = kMaxQueued + 1;

// XAudio2 moves to another device by itself when the default one changes. It tells here when there is none left.
struct Device : IXAudio2EngineCallback {
    IXAudio2* xa = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
    std::atomic<HRESULT> error{S_OK};

    void STDMETHODCALLTYPE OnProcessingPassStart() override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT hr) override { error = FAILED(hr) ? hr : E_FAIL; }

    HRESULT Open() {
        error = S_OK;
        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        wf.nChannels = 2;
        wf.nSamplesPerSec = kRate;
        wf.wBitsPerSample = 32;
        wf.nBlockAlign = 8;
        wf.nAvgBytesPerSec = kRate * 8;
        HRESULT hr = XAudio2Create(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
        if (SUCCEEDED(hr)) hr = xa->RegisterForCallbacks(this);
        if (SUCCEEDED(hr)) hr = xa->CreateMasteringVoice(&master);
        if (SUCCEEDED(hr)) hr = xa->CreateSourceVoice(&voice, &wf);
        if (SUCCEEDED(hr)) hr = master->SetVolume(float(app::Get().volume) / 100.0f);
        if (SUCCEEDED(hr)) hr = voice->Start();
        if (FAILED(hr)) Close();
        return hr;
    }
    void Close() {
        if (voice) voice->DestroyVoice();
        if (master) master->DestroyVoice();
        if (xa) xa->Release();  // nothing reads the blocks after this
        voice = nullptr;
        master = nullptr;
        xa = nullptr;
    }
};

using Render = std::function<void(float*, uint32_t)>;

// Keeps the device fed until it is lost, and tells why it was.
HRESULT Play(Device& device, const Render& render, std::vector<float>& blocks) {
    uint32_t depth = kMinQueued;
    uint64_t fed = GetTickCount64(), quiet = fed;
    uint32_t wait = 60;  // seconds without a crackle until a shorter queue is tried
    bool shortened = false;
    for (uint32_t n = 0;;) {
        if (const HRESULT hr = device.error; FAILED(hr)) return hr;
        XAUDIO2_VOICE_STATE st;
        device.voice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        const uint64_t now = GetTickCount64();
        if (n && !st.BuffersQueued) {
            // a starved voice crackles: queue one block more each time, up to kMaxQueued
            quiet = now;
            if (depth < kMaxQueued) {
                depth++;
                LOGR("audio: output starved, queueing %u ms", depth * 10);
                if (shortened) wait = std::min(wait * 2, 3600u);
                shortened = false;
            }
        } else if (depth > kMinQueued && now - quiet > wait * 1000ull) {
            depth--;  // each block is delay
            quiet = now;
            shortened = true;
        }
        if (st.BuffersQueued >= depth) {
            if (now - fed > 2000) return XAUDIO2_E_DEVICE_INVALIDATED;  // nothing plays any more
            Sleep(2);
            continue;
        }
        fed = now;
        float* b = &blocks[(n % kSlots) * kFrames * 2];
        render(b, kFrames);
        XAUDIO2_BUFFER xb{};
        xb.AudioBytes = kFrames * 8;
        xb.pAudioData = reinterpret_cast<const BYTE*>(b);
        if (const HRESULT hr = device.voice->SubmitSourceBuffer(&xb); FAILED(hr)) return hr;
        n++;  // only a submitted buffer takes a slot, XAudio2 still reads the queued ones
    }
}

}  // namespace

void StartOutput(Render render) {
    std::thread([render] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);  // a late block is a crackle
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::vector<float> blocks(kSlots * kFrames * 2);
        Device device;
        bool silent = false;
        for (int lines = 0;;) {
            HRESULT hr = device.Open();
            const bool open = SUCCEEDED(hr);
            if (open) {
                if (silent && lines++ < 20) LOGR("audio: sound is back");
                hr = Play(device, render, blocks);
                device.Close();
            }
            if ((open || !silent) && lines++ < 20)
                LOGE("audio: %s (%08X), the game goes on without sound", open ? "device lost" : "no device", unsigned(hr));
            silent = true;
            // The game waits for its sounds to end, so they are still mixed, for nobody, until there is a device again.
            using namespace std::chrono;
            auto next = steady_clock::now();
            for (const auto until = next + milliseconds(open ? 200 : 2000); next < until; std::this_thread::sleep_until(next)) {
                render(blocks.data(), kFrames);
                next += milliseconds(10);
            }
        }
    }).detach();
}

}  // namespace audio
