// The title's Direct3D 8 calls drawn with Direct3D 12
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <imgui.h>
#include <backends/imgui_impl_dx12.h>
#include <backends/imgui_impl_win32.h>

#include "app/app.h"
#include "core/diag.h"
#include "core/health.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/raster_size.h"
#include "gpu/record_file.h"
#include "gpu/upscale.h"
#include "gpu/ext.h"
#include "gpu/shader_code.h"
#include "gpu/shaders.h"
#include "gpu/texture.h"
#include "gpu/vertex.h"
#include "kernel/kernel.h"

using Microsoft::WRL::ComPtr;

#include "video_menu.inc"
#include "movie_stream.inc"
#include "smaa_shader.inc"
namespace gpu {

namespace {

constexpr int kFrames = 3;
constexpr uint64_t kStaleFrames = 8;  // frames a target may go unused and still be read back
constexpr uint64_t kUploadSize = 64ull << 20;
// a draw starting with less than this left in the frame's ring waits for the GPU and starts the ring over
constexpr uint64_t kUploadReserve = 8ull << 20;
constexpr uint32_t kSrvCount = 3 * 32768;
constexpr uint32_t kTableViews = 4;  // texture views in the root signature's table
constexpr uint64_t kShowUpload = 16ull << 20;  // for one picture's blit, filters and movie, apart from the game's
constexpr uint32_t kShowSrvs = 256;
constexpr uint32_t kSamplerCount = 2048;
constexpr uint32_t kRtvCount = 1024;
constexpr uint32_t kDsvCount = 256;
constexpr DXGI_FORMAT kBgra = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr uint32_t kQueries = 8192;  // occlusion queries in flight, several frames of counted draws
constexpr uint32_t kNoQuery = ~0u;

// perf diagnostic: where a frame's time goes, logged once a second with diag::Perf
using PerfClock = std::chrono::steady_clock;
double PerfMs(PerfClock::time_point t) {
    return std::chrono::duration<double, std::milli>(PerfClock::now() - t).count();
}
struct Perf {
    // milliseconds
    double draw = 0;
    double assemble = 0;
    double bind = 0;
    double sig = 0;
    double texup = 0;
    double compile = 0;
    double clear = 0;
    double copy = 0;
    double present = 0;
    double wait = 0;
    double swap = 0;
    double sync = 0;
    // counts and bytes
    uint64_t draws = 0;
    uint64_t verts = 0;
    uint64_t upload = 0;
    uint64_t overflow = 0;
    uint64_t sigs = 0;
    uint64_t sig_bytes = 0;
    uint64_t texups = 0;
    uint64_t texup_bytes = 0;
    uint64_t newtex = 0;
    uint64_t targets = 0;
    uint64_t rtups = 0;
    uint64_t shrinks = 0;
    uint64_t syncs = 0;
    uint64_t psos = 0;
    uint64_t shaders = 0;
    uint64_t raw = 0;
    uint64_t lates = 0;
};
Perf g_perf;
struct PerfScope {
    double& acc;
    PerfClock::time_point t = PerfClock::now();
    ~PerfScope() { acc += PerfMs(t); }
};

// F3 captures only with diag::CaptureDir set
bool CaptureOn() {
    if (diag::CaptureDir().empty()) LOG_FIRST(1, "capture: set XBE_CAPTURE_DIR");
    return !diag::CaptureDir().empty();
}

const char* kBlitHlsl = R"(
cbuffer B : register(b1) { float4 uvrect; float4 opts; };
Texture2D img : register(t0);
Texture2D lut : register(t1);
SamplerState ls : register(s0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uvrect.xy + t * uvrect.zw;
    return o;
}
float4 psmain(O i) : SV_Target {
    float4 c = 0;
    int n = max((int)opts.z, 1);
    float2 px = fwidth(i.uv);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) c += img.SampleLevel(ls, i.uv + px * ((float2(x, y) + 0.5) / n - 0.5), 0);
    c /= n * n;
    c.rgb *= opts.w;
    if (opts.x > 0) c.rgb = float3(lut.Sample(ps, float2(c.r, 0.5)).r, lut.Sample(ps, float2(c.g, 0.5)).g, lut.Sample(ps, float2(c.b, 0.5)).b);
    return float4(c.rgb, opts.y > 0 ? c.a : 1);
}
)";

const char* kDepthHlsl = R"(
Texture2D<float> img : register(t0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float psmain(O i) : SV_Depth { return img.SampleLevel(ps, i.uv, 0); }
)";

float Bits(uint32_t v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

void Color(uint32_t argb, float* o) {
    o[0] = ((argb >> 16) & 255) / 255.0f;
    o[1] = ((argb >> 8) & 255) / 255.0f;
    o[2] = (argb & 255) / 255.0f;
    o[3] = (argb >> 24) / 255.0f;
}

// D3DBLEND, the console uses GL values
constexpr uint32_t kBlendDestColor = 0x306;  // D3DBLEND_DESTCOLOR

D3D12_BLEND Blend(uint32_t v, bool alpha) {
    switch (v) {
        case 0: return D3D12_BLEND_ZERO;
        case 1: return D3D12_BLEND_ONE;
        case 0x300: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
        case 0x301: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
        case 0x302: return D3D12_BLEND_SRC_ALPHA;
        case 0x303: return D3D12_BLEND_INV_SRC_ALPHA;
        case 0x304: return D3D12_BLEND_DEST_ALPHA;
        case 0x305: return D3D12_BLEND_INV_DEST_ALPHA;
        case kBlendDestColor: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
        case 0x307: return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
        case 0x308: return D3D12_BLEND_SRC_ALPHA_SAT;
        case 0x8001: case 0x8003: return D3D12_BLEND_BLEND_FACTOR;
        case 0x8002: case 0x8004: return D3D12_BLEND_INV_BLEND_FACTOR;
        default: return D3D12_BLEND_ONE;
    }
}

// D3DBLENDOP, GL values
D3D12_BLEND_OP BlendOp(uint32_t v) {
    switch (v) {
        case 0x800A: return D3D12_BLEND_OP_SUBTRACT;
        case 0x800B: return D3D12_BLEND_OP_REV_SUBTRACT;
        case 0x8007: return D3D12_BLEND_OP_MIN;
        case 0x8008: return D3D12_BLEND_OP_MAX;
        default: return D3D12_BLEND_OP_ADD;
    }
}

// D3DCMP_NEVER 0x200 to D3DCMP_ALWAYS 0x207, D3D12's order from 1
D3D12_COMPARISON_FUNC Cmp(uint32_t v) {
    uint32_t n = v >= 0x200 && v <= 0x207 ? v - 0x200 : 7;
    return D3D12_COMPARISON_FUNC(n + 1);
}

// D3DSTENCILOP, GL values
D3D12_STENCIL_OP StencilOp(uint32_t v) {
    switch (v) {
        case 0: return D3D12_STENCIL_OP_ZERO;
        case 0x1E01: return D3D12_STENCIL_OP_REPLACE;
        case 0x1E02: return D3D12_STENCIL_OP_INCR_SAT;
        case 0x1E03: return D3D12_STENCIL_OP_DECR_SAT;
        case 0x150A: return D3D12_STENCIL_OP_INVERT;
        case 0x8507: return D3D12_STENCIL_OP_INCR;
        case 0x8508: return D3D12_STENCIL_OP_DECR;
        default: return D3D12_STENCIL_OP_KEEP;
    }
}

// D3DTADDRESS: 1 wrap, 2 mirror, 3 clamp, 4 border, 5 clamp to edge
D3D12_TEXTURE_ADDRESS_MODE Address(uint32_t v) {
    switch (v) {
        case 2: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
        case 3: case 5: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        case 4: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        default: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    }
}

DXGI_FORMAT HostFormat(Host h) {
    switch (h) {
        case Host::BC1: return DXGI_FORMAT_BC1_UNORM;
        case Host::BC2: return DXGI_FORMAT_BC2_UNORM;
        case Host::BC3: return DXGI_FORMAT_BC3_UNORM;
        case Host::R32F: return DXGI_FORMAT_R32_FLOAT;
        default: return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
}

constexpr uint32_t kFmtD16 = 0x2C;     // D3DFMT_D16
constexpr uint32_t kFmtLinD16 = 0x30;  // D3DFMT_LIN_D16

// TexInfo::shadow of a depth texture
uint8_t ShadowDepthKind(uint32_t format) { return format == kFmtD16 || format == kFmtLinD16 ? 2 : 1; }

// bytes per row of a 32 bit surface in guest memory, rounded to 64
uint32_t GuestPitch(uint32_t width) { return (width * 4 + 63) & ~63u; }

// a colour target the console keeps 32 bit linear, GuestPitch apart; the others (16 bit, swizzled) go through
// EncodeLevel, as FIFA Street 2's pitch editor reads back its R5G6B5 composite
bool Linear32(const Target& t) { return Format(t.guest.format).bits == 32 && t.guest.linear; }

// rows of a texture upload start D3D12_TEXTURE_DATA_PITCH_ALIGNMENT apart
uint32_t UploadPitch(uint32_t row_bytes) { return (row_bytes + 255) & ~255u; }

D3D12_RESOURCE_DESC BufferDesc(uint64_t bytes) {
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = bytes;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return bd;
}

// one level, one sample: callers set Flags where they differ
D3D12_RESOURCE_DESC Texture2DDesc(DXGI_FORMAT fmt, uint64_t w, uint32_t h) {
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = w;
    td.Height = h;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    return td;
}

// MemSig hashes a surface up to kSigWholeMax bytes whole, a bigger one as evenly spaced samples
constexpr uint32_t kSigWholeMax = 65536;
constexpr uint32_t kSigSamples = 64;
constexpr uint32_t kSigSampleBytes = 64;

uint64_t MemSig(uint32_t data, uint32_t total) {
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(data));
    uint64_t sig = Hash(&total, sizeof(total));
    g_perf.sigs++;
    g_perf.sig_bytes += total <= kSigWholeMax ? total : kSigSamples * kSigSampleBytes;
    if (total <= kSigWholeMax) return Hash(p, total, sig);
    for (uint32_t i = 0; i < kSigSamples; i++) {
        const uint8_t* sample = p + uint64_t(total - kSigSampleBytes) * i / (kSigSamples - 1);
        sig = Hash(sample, kSigSampleBytes, sig);
    }
    return sig;
}

// MemSig samples a big surface and misses small writes (XFONT text): after a Sync every byte is compared
bool Changed(const Target& t) {
    if (t.drawn || t.read.empty()) return false;
    uint32_t row = t.gw * 4;
    uint32_t pitch = GuestPitch(t.gw);
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(t.data));
    for (uint32_t y = 0; y < t.gh; y++) {
        if (std::memcmp(p + size_t(y) * pitch, &t.read[size_t(y) * row], row)) return true;
    }
    return false;
}

// a lock alone proves nothing, reads lock too: only changed bytes mean the CPU wrote it
bool LatchCpuWrite(Target& t) {
    uint64_t e = DirtyEpoch(t.data);
    if (e <= t.epoch) return false;
    t.epoch = e;
    uint64_t sig = MemSig(t.data, t.bytes);
    if (sig == t.sig && !Changed(t)) return false;
    t.sig = sig;
    return true;
}

struct Tex {
    bool startupFont = false;
    ComPtr<ID3D12Resource> res;
    TextureDesc d;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    uint32_t levels = 1;
    uint64_t sig = 0;
    uint64_t frame = 0;
    uint64_t palette = 0;  // hash of the colours a P8 texture was decoded with
    uint8_t flags = 0;  // Extension::Decoded's
};

struct PsoKey {
    uint64_t vs;
    uint64_t ps;
    uint32_t regs;
    uint32_t topo;
    uint32_t has_rt;
    uint32_t has_ds;
    uint32_t elements[16];  // per register: DXGI format, buffer << 8, offset << 16
    uint32_t blend;
    uint32_t src;
    uint32_t dst;
    uint32_t op;
    uint32_t wmask;
    uint32_t zen;
    uint32_t zwrite;
    uint32_t zfunc;
    uint32_t sten;
    uint32_t sfunc;
    uint32_t smask;
    uint32_t swmask;
    uint32_t sfail;
    uint32_t szfail;
    uint32_t spass;
    uint32_t cull;
    uint32_t ccw;
    uint32_t fill;
    int32_t zbias;
    float zslope;
    uint32_t rtfmt;
    uint32_t samples;
    uint32_t mv;  // motion and reactive targets bound beside the colour
};

#include "pipeline_builder.inc"

// Blit's settings past the source and its rectangle
struct BlitOptions {
    bool gamma = false;       // through the gamma lookup
    bool alpha = false;       // the source's alpha, else 1
    uint32_t taps = 1;        // n x n box filter per pixel
    float mul = 1;            // colour scale
    DXGI_FORMAT rtv = kBgra;  // the target's format
    uint32_t samples = 1;
    bool over = false;        // premultiplied over the target, which keeps its alpha
};

// Shrink's settings past the source and the size
struct ShrinkOptions {
    uint32_t taps = 1;
    // into: a copy from an earlier call to draw over again, in state into_state
    ID3D12Resource* into = nullptr;
    D3D12_RESOURCE_STATES into_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    float mul = 1;
};

// a draw's four texture stages: BindStageTexturesAndTargets fills them, the constants, views and samplers read them
struct DrawTextures {
    TexInfo info[4];
    D3D12_SHADER_RESOURCE_VIEW_DESC sv[4];
    ID3D12Resource* res[4];
    bool rt[4] = {};            // stage samples a render target
    float k[4] = {1, 1, 1, 1};  // Extension::Sample's k
    float wide[4] = {};         // texels per console texel of a target read into a smaller one, 0 otherwise
};

// a draw's four texture views, compared whole: two sets are the same only when every resource and view is
struct ViewSet {
    ID3D12Resource* res[4];
    D3D12_SHADER_RESOURCE_VIEW_DESC sv[4];
    bool operator==(const ViewSet& o) const {
        return !std::memcmp(res, o.res, sizeof(res)) && !std::memcmp(sv, o.sv, sizeof(sv));
    }
};
struct ViewSetHash {
    size_t operator()(const ViewSet& v) const { return size_t(Hash(v.sv, sizeof(v.sv), Hash(v.res, sizeof(v.res)))); }
};

// a draw's shaders: what they are made from, their cache keys, the hashes Compile returned and the compiled blobs
struct DrawShaders {
    bool prog = false;  // a vertex program, else the fixed function pipeline
    bool quad = false;
    bool fixed_transform = false;  // fixed function on untransformed vertices: the shader reads matrices and lights
    bool motion = false;           // a back buffer draw under temporal anti-aliasing: motion vectors
    FixedKey fk;
    uint64_t vkey = 0;
    uint64_t vh = 0;
    uint64_t pkey = 0;
    uint64_t ph = 0;
    ID3DBlob* vs_code = nullptr;
    ID3DBlob* ps_code = nullptr;
};

// the render target's console size in pixels, or the depth buffer's without one
struct GuestExtent {
    uint32_t w;
    uint32_t h;
};

// ------------------------------------------------------------------------------------------------ GPU lost
// DRED: when the GPU drops the device (a hang, a page fault), the driver keeps the last operations of each command
// list and the faulting address, for the log
void EnableDred() {
    ComPtr<ID3D12DeviceRemovedExtendedDataSettings> s;
    if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&s)))) return;
    s->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    s->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
}

const char* BreadcrumbName(D3D12_AUTO_BREADCRUMB_OP op) {
    static const char* names[] = {"SetMarker", "BeginEvent", "EndEvent", "DrawInstanced", "DrawIndexedInstanced",
                                  "ExecuteIndirect", "Dispatch", "CopyBufferRegion", "CopyTextureRegion", "CopyResource",
                                  "CopyTiles", "ResolveSubresource", "ClearRenderTargetView", "ClearUnorderedAccessView",
                                  "ClearDepthStencilView", "ResourceBarrier", "ExecuteBundle", "Present",
                                  "ResolveQueryData", "BeginSubmission", "EndSubmission"};
    return unsigned(op) < std::size(names) ? names[op] : "other";
}

// the player told why the game closes, in the system's language, before the crash path: the launcher only said it
// closed with code 0xC0000409, which is abort's (reports 1645/1649-1652, an integrated GPU hung in a gamebreaker).
// The box goes onto the game's monitor (it would open on the main one) and over the borderless window
HHOOK g_box_hook = nullptr;
LRESULT CALLBACK BoxToGameMonitor(int code, WPARAM wp, LPARAM lp) {
    if (code == HCBT_ACTIVATE) {
        HWND box = reinterpret_cast<HWND>(wp);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT r{};
        if (GetMonitorInfoW(MonitorFromWindow(static_cast<HWND>(app::Window()), MONITOR_DEFAULTTOPRIMARY), &mi) &&
            GetWindowRect(box, &r)) {
            const RECT& m = mi.rcWork;
            int w = r.right - r.left, h = r.bottom - r.top;
            SetWindowPos(box, HWND_TOPMOST, m.left + (m.right - m.left - w) / 2, m.top + (m.bottom - m.top - h) / 2, 0, 0,
                         SWP_NOSIZE);
        }
        UnhookWindowsHookEx(g_box_hook);
        g_box_hook = nullptr;
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void Tell(const wchar_t* text) {
    if (HWND w = static_cast<HWND>(app::Window())) ShowWindowAsync(w, SW_MINIMIZE);
    g_box_hook = SetWindowsHookExW(WH_CBT, BoxToGameMonitor, nullptr, GetCurrentThreadId());
    MessageBoxW(nullptr, text, app::kGame.short_title, MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
    if (g_box_hook) UnhookWindowsHookEx(g_box_hook);
    g_box_hook = nullptr;
}

void TellGpuLost() {
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_PORTUGUESE:
        Tell(L"O jogo perdeu a conex\u00e3o com a placa de v\u00eddeo e precisa fechar.\n\n"
             L"Ao reiniciar, pressione F11 e reduza o MSAA ou a escala de renderiza\u00e7\u00e3o. "
             L"Se o problema persistir, atualize o driver de v\u00eddeo.");
        break;
    case LANG_SPANISH:
        Tell(L"El juego perdi\u00f3 la conexi\u00f3n con la tarjeta gr\u00e1fica y debe cerrarse.\n\n"
             L"Al reiniciar, pulsa F11 y reduce el MSAA o la escala de renderizado. "
             L"Si el problema persiste, actualiza el controlador de la tarjeta gr\u00e1fica.");
        break;
    default:
        Tell(L"The game lost access to the graphics device and needs to close.\n\n"
             L"After restarting, press F11 and lower MSAA or render scale. "
             L"If this keeps happening, update your graphics driver.");
    }
}
void TellNoRenderer() {
    const wchar_t* text;
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_PORTUGUESE:
        text = L"N\u00e3o foi poss\u00edvel iniciar o Direct3D 12, ent\u00e3o o jogo precisa fechar.\n\n"
               L"No Windows: atualize o driver da placa de v\u00eddeo e confira se ela aceita o Direct3D 12.\n"
               L"No Linux e no SteamOS: feche o jogo por completo e abra de novo; se continuar, atualize o Proton.\n\n"
               L"O motivo est\u00e1 no arquivo de log, na pasta logs.";
        break;
    case LANG_SPANISH:
        text = L"No se pudo iniciar Direct3D 12, as\u00ed que el juego tiene que cerrarse.\n\n"
               L"En Windows: actualiza el controlador de la tarjeta gr\u00e1fica y comprueba que admite Direct3D 12.\n"
               L"En Linux y SteamOS: cierra el juego por completo y \u00e1brelo otra vez; si sigue igual, actualiza "
               L"Proton.\n\nEl motivo est\u00e1 en el archivo de registro, en la carpeta logs.";
        break;
    default:
        text = L"Direct3D 12 could not be started, so the game has to close.\n\n"
               L"Check that your GPU supports Direct3D 12 and update your graphics driver. "
               L"On Linux or SteamOS, try updating Proton.\n\nSee the logs folder for details.";
        break;
    }
    Tell(text);
}

// a Present that found the device gone: the reason and what DRED kept go to the log, the player is told, then the
// crash path (a dump, and the launcher's error report)
void CheckPresent(ID3D12Device* dev, HRESULT hr) {
#ifdef FS2_STABILITY_TESTS
    // Simulate a failed Present without removing a real device.
    if (std::getenv("FS2_TEST_GPU_LOST")) hr = DXGI_ERROR_DEVICE_REMOVED;
#endif
    if (hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET && hr != DXGI_ERROR_DEVICE_HUNG) {
        if (FAILED(hr)) LOG_FIRST(8, "d3d12: Present failed: %08lX", (unsigned long)hr);
        return;
    }
    LOGE("d3d12: the GPU dropped the device (Present %08lX, reason %08lX)", (unsigned long)hr,
         (unsigned long)dev->GetDeviceRemovedReason());
    ComPtr<ID3D12DeviceRemovedExtendedData> d;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&d)))) {
        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT b{};
        if (SUCCEEDED(d->GetAutoBreadcrumbsOutput(&b)))
            for (auto* n = b.pHeadAutoBreadcrumbNode; n; n = n->pNext) {
                UINT done = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
                if (done >= n->BreadcrumbCount) continue;  // that list finished
                LOGE("  list %ls: %u of %u operations done", n->pCommandListDebugNameW ? n->pCommandListDebugNameW : L"?",
                     done, n->BreadcrumbCount);
                for (UINT i = done > 6 ? done - 6 : 0; i < std::min(done + 3, n->BreadcrumbCount); i++)
                    LOGE("  %s %4u %s", i == done ? ">" : " ", i, BreadcrumbName(n->pCommandHistory[i]));
            }
        D3D12_DRED_PAGE_FAULT_OUTPUT f{};
        if (SUCCEEDED(d->GetPageFaultAllocationOutput(&f)) && f.PageFaultVA) {
            LOGE("  page fault at GPU address %llX", (unsigned long long)f.PageFaultVA);
            int shown = 0;
            for (auto* a = f.pHeadExistingAllocationNode; a && shown < 8; a = a->pNext, shown++)
                LOGE("    near %ls (live)", a->ObjectNameW ? a->ObjectNameW : L"unnamed");
            for (auto* a = f.pHeadRecentFreedAllocationNode; a && shown < 16; a = a->pNext, shown++)
                LOGE("    near %ls (freed)", a->ObjectNameW ? a->ObjectNameW : L"unnamed");
        }
    }
    logx::Flush();
    TellGpuLost();
    std::abort();
}

class D3D12Backend final : public Backend, public Context {
public:
    bool Init(uint32_t width, uint32_t height) override;
    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
               uint32_t stencil) override;
    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override;
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points) override;
    void Present(const Surface& front) override;
    void Sync(uint32_t data, uint32_t size) override;
    void SyncLate(uint32_t data) override;
    bool DeliverLate(uint32_t data) override;
    void RecordLate(uint32_t data) override;
    void Flush() override;
    void SetGamma(const uint8_t* ramp) override;
    void ClearReport() override { counted_.clear(); }
    void Prepare(const VertexShader& vs) override {
        if (!vs.program.empty()) builder_.AddProgram(ProgramHash(vs.program), vs.program);
    }
    void Prepare(const PixelShader& ps) override { builder_.AddCombiners(CombinersOf(ps.def)); }
    uint32_t LastReport(uint32_t report) override;
    bool BeginReplay(float weight) override;
    // Keep only the game render, before presentation. Never read the desktop.
    struct TraceSlot {
        ComPtr<ID3D12Resource> rb;
        uint64_t fence=0,seq=0;
        uint32_t type=0;
    };
    ComPtr<ID3D12Resource> trace_down_;
    TraceSlot trace_[8];
    struct Picture {
        uint64_t seq;
        uint32_t type;
        uint32_t pad;
        uint8_t bgra[384*216*4];
    };
    std::vector<Picture> history_;
    uint64_t trace_seq_=0, stored_=0;
    bool pressed_=false;
    unsigned trace_count_=0;
    void TracePicture(Target& t,const char* kind) {
        static const bool on=std::getenv("FS2_TRACE_FLASH")!=nullptr;
        if (!on) return;
        Resolve(t);
        constexpr unsigned w=384,h=216,N=360;
        if (history_.empty()) history_.resize(N);
        auto& slot=trace_[trace_seq_%8];
        if (!slot.rb) {
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
            auto desc=BufferDesc(w*h*4);
            if (FAILED(dev_->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&slot.rb)))) return;
        }
        if (slot.fence) {
            if (slot.fence>fence_->GetCompletedValue()) return;
            void* p=nullptr;
            if (FAILED(slot.rb->Map(0,nullptr,&p))) return;
            auto& pic=history_[stored_++%N];
            pic.seq=slot.seq;pic.type=slot.type;
            std::memcpy(pic.bgra,p,sizeof(pic.bgra));
            D3D12_RANGE none{0,0};slot.rb->Unmap(0,&none);slot.fence=0;
        }
        bool key=(GetAsyncKeyState(VK_F8)&0x8000)!=0;
        static bool automatic=std::getenv("FS2_TRACE_AUTO")!=nullptr;
        bool save=(key&&!pressed_&&stored_) || (automatic && stored_>=3600 && stored_%N==0 && trace_count_<8);
        pressed_=key;
        if (save && trace_count_<12) {
            auto dir=app::ExeDir()/"flash-captures";std::error_code ec;
            std::filesystem::create_directories(dir,ec);
            auto path=dir/(std::to_string(GetCurrentProcessId())+"-"+std::to_string(stored_)+".raw");
            if (auto f=_wfopen(path.c_str(),L"wb")) {
                bool ok=true;
                for (uint64_t i=stored_>N?stored_-N:0;i<stored_;++i)
                    if (std::fwrite(&history_[i%N],sizeof(Picture),1,f)!=1) {ok=false;break;}
                if(std::fclose(f)) ok=false;
                ++trace_count_;
                LOGR("flash capture %u, end %llu, success %u",trace_count_,(unsigned long long)stored_,unsigned(ok));
            }
        }
        auto down=Shrink(t.res.Get(),t.state,t.fmt,w,h,{.into=trace_down_.Get(),.mul=t.range});
        if (!down) return;
        trace_down_=down;
        D3D12_TEXTURE_COPY_LOCATION dl{slot.rb.Get(),D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        dl.PlacedFootprint.Footprint={DXGI_FORMAT_B8G8R8A8_UNORM,w,h,1,w*4};
        D3D12_TEXTURE_COPY_LOCATION sl{down.Get(),D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        cl_->CopyTextureRegion(&dl,0,0,0,&sl,nullptr);
        slot.seq=trace_seq_++;slot.type=!std::strcmp(kind,"interp")?1:(!std::strcmp(kind,"real")?2:0);
        slot.fence=fence_value_+1;
    }

    void SaveDumps();
    std::vector<std::pair<int, std::string>> dumps_;
    void DumpPresented(Target& t, const char* kind);  // FS2_INTERP_DUMP=N: the pictures of presents N to N+7
    bool HoldFrame(const Surface& front) override;
    int EndReplay(const Surface& front) override;
    int KeepHeld() override;
    void EndFrame() override;
    void ShowPicture(int n) override;
    void DropPicture(int n) override;
    double GpuMs() override { return timed_[0].ms; }
    double ShowMs() override { return timed_[1].ms; }
    int Behind() override;
    double WaitedMs() override { return std::exchange(waited_ms_, 0.0); }
    // done once the list being recorded, the next fence value, has run
    void GetReport(uint32_t report) override { reports_.push_back({report, counted_, fence_value_ + 1}); }

    ID3D12Device* Device() override { return dev_.Get(); }
    ID3D12GraphicsCommandList* List() override { return cl_.Get(); }
    void Release(ComPtr<ID3D12Resource> r) override { CurrentFrame().garbage.push_back(std::move(r)); }
    D3D12_CPU_DESCRIPTOR_HANDLE View(const Target& t) override { return Cpu(rtv_heap_.Get(), t.view, rtv_inc_); }
    void Unbind() override { bound_rt_ = bound_ds_ = nullptr; }
    void Capture(Target& t, const char* tag, float mul) override;
    float Scale() const override { return scale_; }
    void GuestSize(uint32_t& w, uint32_t& h) const override {
        w = guest_w_;
        h = guest_h_;
    }
    uint64_t Presents() const override { return presents_; }

private:
    struct Frame {
        ComPtr<ID3D12CommandAllocator> alloc;
        ComPtr<ID3D12Resource> upload;
        uint8_t* map = nullptr;
        uint64_t used = 0;
        uint64_t fence = 0;
        std::vector<ComPtr<ID3D12Resource>> garbage;
        uint32_t srv = 0;
    };
    struct Alloc {
        ID3D12Resource* res;
        uint64_t off;
        uint8_t* cpu;
        D3D12_GPU_VIRTUAL_ADDRESS gpu;
    };

    Alloc Upload(uint64_t size, uint64_t align = 256);
    Frame& CurrentFrame() { return frames_[frame_ % kFrames]; }
    uint32_t AllocViewTable(uint32_t used);
    void RewindViews();
    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(ID3D12DescriptorHeap* h, uint32_t i, uint32_t inc) {
        auto c = h->GetCPUDescriptorHandleForHeapStart();
        c.ptr += size_t(i) * inc;
        return c;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(ID3D12DescriptorHeap* h, uint32_t i, uint32_t inc) {
        auto g = h->GetGPUDescriptorHandleForHeapStart();
        g.ptr += uint64_t(i) * inc;
        return g;
    }
    void Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES want) override;
    void Begin();
    void Submit(bool wait);
    void WaitFence(uint64_t value);
    void SetFullViewport(uint32_t w, uint32_t h);
    void SetBlitTarget(D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint32_t w, uint32_t h);
    void Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], bool gamma, bool alpha, uint32_t taps = 1,
              float mul = 1, DXGI_FORMAT rtv = kBgra) override {
        Blit(src, fmt, uvrect, BlitOptions{.gamma = gamma, .alpha = alpha, .taps = taps, .mul = mul, .rtv = rtv});
    }
    void Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], const BlitOptions& o);
    uint32_t EnsureBlitSamplers();
    void DrawFullScreen(ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS cb, uint32_t srv_slot,
                        std::optional<uint32_t> sampler_slot = {});
    ID3D12Resource* Feedback(Target& t) override;
    ID3D12Resource* Halved(Target& t);
    unsigned samples_ = 1;
    unsigned RequestedSamples() const;
    void RasterTarget(Target& t);
    void ResolveColour(Target& t, ID3D12Resource* to, D3D12_RESOURCE_STATES& state);
    void ResolveSamples(Target& t);
    void Resolve(Target& t) {
        ResolveSamples(t);
        if (t.range != 1 && ext_) ext_->Resolve(*this, t);
    }
    // Pass, then its step
    void Pass(const char* hlsl, const char* entry, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE rh, uint32_t w,
              uint32_t h, ID3D12Resource* const src[3], const DXGI_FORMAT fmt[3], const float p[8],
              float blend) override;
    ID3D12PipelineState* EnsurePassPipeline(const char* hlsl, const char* entry, DXGI_FORMAT rtv, float blend);
    // Draw, in call order, each callee right after its caller
    bool DepthCopy(const State& s);
    ID3D12PipelineState* EnsureDepthCopyPipeline(UINT samples, bool resolve);
    void DrawDepthCopy(Target& src, Target& dst, ID3D12PipelineState* pso);
    bool AssembleDraw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices,
                      Assembled& a);
    bool BindTargets(const State& s);
    void EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh);
    bool BindStageTexturesAndTargets(const State& s, DrawTextures& stages);
    ID3D12Resource* BindTexture(const State& s, int stage, DrawTextures& stages);
    ID3D12Resource* BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t, bool box,
                                      DrawTextures& stages);
    ID3D12Resource* BindGuestTexture(const State& s, int stage, const TextureDesc& d, const FormatInfo& fi,
                                     DrawTextures& stages);
    bool CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key);
    ComPtr<ID3D12Resource> startupAtlas_;
    void UploadTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint8_t* p, const uint32_t* colours,
                       bool same);
    void UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px, uint32_t pitch);
    void EnsurePixelShader(const PixelKey& pk, DrawShaders& sh);
    void BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k);
    void KeyDepthStencil(const State& s, const Assembled& a, PsoKey& k);
    ID3D12PipelineState* EnsurePipeline(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk,
                                        const PsoKey& k);
    void PreparePipelines();
    void UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k, const DrawTextures& stages,
                         GuestExtent size, bool from_edge, DrawConstants& c);
    void FillTextureConstants(const State& s, const DrawTextures& stages, DrawConstants& c);
    void FillTexelConstants(int i, const TextureDesc& d, const DrawTextures& stages, DrawConstants& c);
    void CaptureDraw(const State& s, uint32_t prim, uint32_t count, const PsoKey& k, const DrawConstants& c,
                     const DrawTextures& stages);
    void CaptureTextures(const State& s, const DrawTextures& stages);
    void EndDrawCapture(const State& s, const Assembled& a, uint32_t count, const DrawConstants& c);
    void CaptureInputs(const State& s, const Assembled& a, const DrawConstants& c);
    void CaptureShaders(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk);
    void CaptureShader(const char* kind, uint64_t key, const std::string& src);
    uint32_t EnsureViewSet(const DrawTextures& stages);
    void SetTextureViewsAndSamplers(const State& s, DrawTextures& stages, bool clamp);
    uint32_t EnsureStageSamplers(const State& s, const DrawTextures& stages, bool clamp);
    void SetViewportScissor(const State& s, GuestExtent size);
    void SetBlendFactorStencilRef(const State& s);
    void DrawGeometry(const Assembled& a);
    void UploadVertexBuffers(const Assembled& a);
    // visibility tests
    bool EnsureQueries();
    uint32_t BeginCountedDraw(const State& s);
    void EndCountedDraw(uint32_t query);
    float SamplesPerPixel() const;
    void DeliverReports();
    // shaders by source hash: Compile returns the bytecode and sets hash
    ID3DBlob* Compile(const std::string& src, const char* entry, const char* profile, uint64_t& hash);
    // Blit's pipeline
    ID3D12PipelineState* EnsureBlitPipeline(DXGI_FORMAT rtv, bool over, UINT samples);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC FullScreenPipelineDesc(ID3DBlob* vs, ID3DBlob* ps, DXGI_FORMAT rtv) const;
    // Init, in order, each callee right after its caller
    bool CreateDevice();
    bool CreateSwapChain(HWND hwnd);
    bool CreateHeaps();
    uint32_t CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE t, uint32_t n, bool visible, ComPtr<ID3D12DescriptorHeap>& out);
    bool CreateBackBufferViews();
    bool CreateRootSignature();
    bool CreateFrames();
    bool CreateGammaLut();
    void LoadSettings();
    // Present, in call order, each callee right after its caller; DrawFrame runs the two after it
    void FinishCapture(const Surface& front);
    void StartCapture();
    void ResizeSwap();
    void UploadGammaRamp();
    void DrawFrame(Target* t, uint32_t bi);
    void BlitFrame(Target& t);
    void RenderUi();
    HRESULT SwapPresent();
    void ReleaseOldTextures();
    void ResetFrame();
    void CountFps();
    void ApplySettings();
    ComPtr<ID3D12Resource> Shrink(ID3D12Resource* src, D3D12_RESOURCE_STATES& st, DXGI_FORMAT fmt, uint32_t w,
                                  uint32_t h, const ShrinkOptions& o = {});
    bool ReadBack(ID3D12Resource* res, uint32_t w, uint32_t h, std::vector<uint8_t>& out);
    void CapStep(const Surface& rt);
    // a resource CapSave shrinks to w x h and writes, in state *state, colour times mul
    struct CapImage {
        ID3D12Resource* res;
        D3D12_RESOURCE_STATES* state;
        DXGI_FORMAT fmt;
        uint32_t w;
        uint32_t h;
        float mul = 1;
    };
    void CapSave(const CapImage& img, const char* name);
    void CapSave(Target& t, const char* name);
    // a surface's place in targets_: its key, console size and entry, end when it has none
    struct TargetSlot {
        uint32_t data;
        uint64_t key;
        uint32_t gw;
        uint32_t gh;
        std::unordered_map<uint64_t, Target>::iterator it;
        bool sized;  // the entry is there at the surface's size
    };
    Target* FindTarget(const Surface& s, bool depth);
    Target* EnsureTarget(const Surface& s, bool depth);
    // EnsureTarget's steps, in call order
    TargetSlot FindTargetSlot(const Surface& s, bool depth, uint64_t alt);
    uint64_t SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const;
    bool TargetStale(uint32_t data) const;
    void ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it);
    bool GlowSurface(const Surface& s, uint32_t gw, uint32_t gh) const;
    bool CreateTargetResource(Target& t, const Surface& s);
    bool CreateTargetView(Target& t);
    // UploadTarget, then its step
    void UploadTarget(Target& t, const Surface& s);
    ComPtr<ID3D12Resource> CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w, uint32_t h);
    // Clear's arguments past the state
    struct ClearArgs {
        uint32_t count;
        const uint8_t* rects;
        uint32_t flags;
        uint32_t color;
        float z;
        uint32_t stencil;
    };
    void ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<D3D12_RECT>& rs);
    // Copy's guest lists: count src_rects, dst_points 0 or one per rect
    struct CopyList {
        uint32_t count;
        uint32_t src_rects;
        uint32_t dst_points;
    };
    void CopyByDraw(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state, Target& dst_t,
                    const CopyList& l);
    void CopyByRegion(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state, Target& dst_t,
                      const CopyList& l);
    // the target as a guest sized BGRA copy source, and the shrunk copy that holds it when it is not one already
    struct CopySource {
        ID3D12Resource* res;
        ComPtr<ID3D12Resource> down;
    };
    CopySource PrepareCopySource(Target& t, const ShrinkOptions& o);
    // RecordLate's steps, under late_lock_
    struct Late;
    void ResetLate(Late& l, const Target& t);
    ID3D12Resource* PrepareLateSource(Target& t, Late& l);
    void RecordLateCopy(Late& l, uint32_t slot, ID3D12Resource* src);

    ComPtr<IDXGIFactory4> factory_;
    ComPtr<ID3D12Device> dev_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<IDXGISwapChain3> swap_;
    ComPtr<ID3D12Resource> bb_[kFrames];
    ComPtr<ID3D12Fence> fence_;
    HANDLE event_ = nullptr;
    uint64_t fence_value_ = 0;
    double waited_ms_ = 0;
    Frame frames_[kFrames];
    uint64_t frame_ = 0;
    ComPtr<ID3D12GraphicsCommandList> cl_;
    ComPtr<ID3D12DescriptorHeap> srv_heap_;
    ComPtr<ID3D12DescriptorHeap> smp_heap_;
    ComPtr<ID3D12DescriptorHeap> rtv_heap_;
    ComPtr<ID3D12DescriptorHeap> dsv_heap_;
    ComPtr<ID3D12DescriptorHeap> ui_heap_;
    uint32_t srv_inc_ = 0;
    uint32_t smp_inc_ = 0;
    uint32_t rtv_inc_ = 0;
    uint32_t dsv_inc_ = 0;
    std::vector<uint32_t> free_rtv_;
    std::vector<uint32_t> free_dsv_;
    ComPtr<ID3D12RootSignature> root_;
    std::unordered_map<uint64_t, ComPtr<ID3DBlob>> blobs_;
    std::unordered_map<uint64_t, uint64_t> shader_src_;  // vertex and pixel program keys to source hash
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> psos_;
    std::unordered_map<uint64_t, uint32_t> samplers_;
    uint32_t smp_used_ = 0;
    std::unordered_map<uint64_t, Target> targets_;
    std::unordered_map<uint32_t, uint64_t> target_used_;  // target address to the frame it was last used
    std::unordered_set<uint32_t> scenes_;                 // glow sized targets drawn with a depth buffer: no blur
    std::unordered_map<uint64_t, Tex> textures_;  // by data address, a P8 texture's with its palette's above
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> blit_psos_;
    Extension* ext_ = nullptr;
    // one frame capture: every draw in a text file, each target as the frame leaves it, the textures it read
    FILE* cap_ = nullptr;
    std::filesystem::path cap_dir_;
    uint32_t cap_i_ = 0;
    uint32_t cap_rt_ = 0;
    std::unordered_set<uint32_t> cap_seen_;
    std::unordered_set<uint64_t> cap_sh_;
    struct CapTex {
        ComPtr<ID3D12Resource> res;
        DXGI_FORMAT fmt;
        uint32_t data;
        uint32_t w;
        uint32_t h;
    };
    std::vector<CapTex> cap_tex_;
    ComPtr<ID3D12Resource> lut_;
    D3D12_RESOURCE_STATES lut_state_ = D3D12_RESOURCE_STATE_COPY_DEST;
    uint8_t ramp_[768] = {};
    bool ramp_dirty_ = false;
    bool gamma_ = false;
    Target* bound_rt_ = nullptr;
    Target* bound_ds_ = nullptr;
    Target* draw_rt_ = nullptr;  // the draw's targets, the bound ones go when a texture's copy is drawn
    Target* draw_ds_ = nullptr;
    uint32_t guest_w_ = 640;
    uint32_t guest_h_ = 480;
    uint32_t bb_w_ = 0;
    uint32_t bb_h_ = 0;
    float scale_ = 1.0f;
    bool wide_frame_ = false;
    bool WideFrame() const {
        static const bool legacy = std::getenv("FS2_LEGACY_RASTER") != nullptr;
        return !legacy && !ext_ && app::Widescreen();
    }
    // surfaces locked without a wait: copies in flight, the newest finished one goes to guest memory
    struct Late {
        ComPtr<ID3D12Resource> rb[kFrames];
        ComPtr<ID3D12Resource> down;
        D3D12_RESOURCE_STATES down_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
        uint64_t fence[kFrames] = {};
        uint64_t frame[kFrames] = {};
        uint64_t delivered = 0;
        uint32_t gw = 0;
        uint32_t gh = 0;
        uint32_t row_pitch = 0;
        uint32_t next = 0;
        TextureDesc guest;  // the target's console surface, as RecordLate saw it
    };
    std::unordered_map<uint32_t, Late> late_;
    std::mutex late_lock_;                      // DeliverLate runs on the title's thread
    std::atomic<uint64_t> presents_seen_{0};    // presents_ for DeliverLate
    Assembled asm_;  // kept between draws for its buffers
    // visibility tests: an occlusion query per counted draw, summed into report memory once the GPU is done
    struct Query {
        uint32_t index;
        float samples_per_pixel;  // host samples one console pixel covers
    };
    struct Report {
        uint32_t va;
        std::vector<Query> queries;
        uint64_t fence;
    };
    ComPtr<ID3D12QueryHeap> query_heap_;
    ComPtr<ID3D12Resource> query_rb_;
    const uint64_t* query_counts_ = nullptr;
    uint32_t query_next_ = 0;
    std::vector<Query> counted_;  // since the last ClearReport
    std::deque<Report> reports_;
    struct Finished {
        uint32_t pixels = 0;
        uint64_t present = 0;
    };
    std::mutex finished_m_;
    std::unordered_map<uint32_t, Finished> finished_;  // the last result of each report, for LastReport
    bool tearing_ = false;
    uint64_t presents_ = 0;
    // Only the initial boot font can arm this. Never re-arm on a later load.
    bool bootMasked_ = false;
    std::chrono::steady_clock::time_point bootDeadline_{};
    uint64_t movieSeen_ = ~0ull;
    kernel::MoviePath moviePath_, warmedMovie_;
    std::unique_ptr<MovieStream> movieStream_;
    ComPtr<ID3D12Resource> movieImage_;
    std::chrono::steady_clock::time_point movieTick_;
    double movieTime_ = 0;
    int movieFrame_ = -1, movieUploads_ = 0;
    bool moviePlaying_ = false;
    bool BlitMovie(const float* uv);
    std::unordered_map<ViewSet, uint32_t, ViewSetHash> view_sets_;  // made this frame, to their first slot
    // frame interpolation: each draw's uploaded geometry this frame, by draw order, for the replay to reuse
    struct GeoRec {
        bool valid = false;
        D3D12_VERTEX_BUFFER_VIEW vbv[16]{};
        uint32_t vb_count = 0;
        D3D12_INDEX_BUFFER_VIEW ibv{};
        // what Assemble made of the draw, its data apart, once the draw went out: only the constants of a replayed
        // draw differ, so its shape is taken from here
        bool shaped = false;
        uint32_t prim = 0, count = 0;  // the draw it is of
        bool unit = false;             // UnitTexcoords
        bool from_edge = false;        // FromEdge
        uint16_t regs = 0;
        uint32_t vertex_count = 0;
        Topology topology = Topology::Triangles;
        bool strip = false, pretransformed = false;
        uint64_t decode = 0;
        std::array<VertexElement, 16> elements;
        bool index16 = false;
        uint32_t index_count = 0, draw_count = 0;
        int32_t base_vertex = 0;
        void Keep(const Assembled& a, uint32_t of_prim, uint32_t of_count, bool of_unit, bool of_edge);
        void Restore(Assembled& a) const;
    };
    GeoRec* CurrentGeo() { return geo_cur_ < geo_log_.size() ? &geo_log_[geo_cur_] : nullptr; }
    std::vector<GeoRec> geo_log_;
    struct Marker { std::vector<uint8_t> bytes; uint32_t stride, offset; bool screen; uint32_t used=0; };
    std::unordered_map<size_t,Marker> markers_, prior_markers_;
    uint32_t marker_seen_=0, marker_blended_=0;
    void MarkerMotion(const State& s, const Assembled& a);
    size_t geo_cur_ = 0;         // the draw being made: its index in geo_log_
    uint64_t ring_resets_ = 0;   // Submit(true) rewound the upload ring
    uint64_t frame_resets_ = 0;  // ring_resets_ when this frame began
    bool replay_ = false;
    size_t replay_seq_ = 0;
    float replay_weight_ = 1;    // how far from the frame before the replayed draws are
    struct Kept {
        Target t;
        bool used = false;
        uint64_t drawn = 0;  // the drawing queue has finished it at this value of its fence
        uint64_t shown = 0;  // the present queue has read it at this value of its own
    };
    std::vector<Kept> pictures_;  // finished, waiting for their time
    int held_ = -1;                   // the frame itself among them
    bool held_ok_ = false;
    int Keep(Target& t);
    void Kick();
    void SwapLists();
    void PutUp(Target* t, uint64_t drawn);
    void WaitShown();
    // Pictures go up on a queue of their own that the GPU serves first. On the drawing queue one had to wait for all
    // of the next frame and its replays, handed over in one go: in a heavy scene most missed the refresh they were for.
    struct {
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12GraphicsCommandList> cl;
        ComPtr<ID3D12Fence> fence;
        uint64_t fence_value = 0;
        Frame frames[kFrames];
        uint64_t frame = 0;
        uint64_t upload_size = kShowUpload;
        uint32_t srv_base = kSrvCount, srv_per = kShowSrvs;
        Target* bound_rt = nullptr;
        Target* bound_ds = nullptr;
        uint64_t ring_resets = 0;
    } show_;
    ComPtr<ID3D12Fence> drawing_;  // the drawing queue's fence, never swapped: the title's thread reads it at any time
    bool showing_ = false;
    uint64_t shown_wait_ = 0;  // the next drawing waits for this value of the present fence: it writes over what went up then
    uint64_t upload_size_ = kUploadSize;
    uint32_t srv_base_ = 0, srv_per_ = kSrvCount / kFrames;
    ComPtr<ID3D12QueryHeap> stamp_heap_;
    ComPtr<ID3D12Resource> stamp_rb_[2];  // drawing, present: two queues may not write to one buffer at a time
    const uint64_t* stamps_[2] = {};
    uint64_t stamp_hz_ = 0;
    uint32_t renders_ = 1;
    struct Timed {
        bool open = false;
        uint32_t renders[kFrames] = {};  // 0: not measured
        double ms = 0;
    };
    Timed timed_[2]{{.ms = 1}, {.ms = 0.2}};  // the drawing list, for each of a frame's renders, and the present list
    uint64_t went_up_[32][2] = {};  // the GPU's clock before and after the latest presents
    uint32_t went_up_n_ = 0;
    void TimeStamp(int which);
    void ReadStamps();
    // temporal anti-aliasing: the vendor's library, the back buffer's motion, reactive mask and depth beside it,
    // the output, and the held frame's inputs while an interpolated one is made
    struct Aux {
        ComPtr<ID3D12Resource> res;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        uint32_t rtv = ~0u;
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        uint32_t w = 0, h = 0;
    };
    Aux edges_, weights_, blended_;
    ComPtr<ID3D12Resource> area_, search_;
    bool ApplySmaa(Target& t);
    bool UpActive() const;
    bool IsMain(const Target* t) const { return t && !t->depth && presented_.count(t->data); }
    bool EnsureAux(Aux& a, DXGI_FORMAT fmt, uint32_t w, uint32_t h, bool rtv, bool uav);
    void CopyAux(Aux& from, Aux& to);
    int Finish(Target& t, Aux& depth, Aux& motion, Aux& mask, float jx, float jy, float weight, bool up);
    float up_weight_ = 0;  // the last picture through the upscaler, from the frame before (0) to this one (1)
    float up_ms_ = 0;      // time from that picture to the next, 0: measured
    uint64_t aux_id_ = 0;  // counts renders
    bool DepthToR32(Target& ds, Aux& out);
    Target* Upscale(Target& color, Aux& depth, Aux& motion, Aux& mask, float jx, float jy, float motion_scale);
    void UpscalerFailed();
    void NextJitter();
    std::unique_ptr<Upscaler> up_;
    std::string up_key_;          // kind, mode and sizes the library was made for
    bool up_failed_ = false;      // made for up_key_ and failed: not tried again until the settings change
    unsigned up_bad_ = 0;         // dispatches failed in a row
    std::unordered_set<uint32_t> presented_;  // guest data of surfaces the title presented: its back buffers
    bool motion_draw_ = false;    // the draw renders into the back buffer with motion vectors
    uint64_t aux_frame_ = ~0ull;  // the motion and mask targets were cleared for this frame_
    Target* main_ds_ = nullptr;   // the depth buffer drawn with the back buffer
    Aux mv_, mask_, depth32_, out_, held_mv_, held_mask_, held_depth_;
    Target out_t_;                // the output as a target BlitFrame takes
    uint32_t jitter_n_ = 0;
    float jit_x_ = 0, jit_y_ = 0;  // this render's jitter, render pixels
    float held_jit_x_ = 0, held_jit_y_ = 0;
    bool held_up_ = false;        // the held frame's inputs were kept for its anti-aliasing
    std::chrono::steady_clock::time_point up_last_ = std::chrono::steady_clock::now();
    uint64_t dump_n_ = 0;
    double fps_ = 0;
    std::chrono::steady_clock::time_point fps_t_ = std::chrono::steady_clock::now();
    uint64_t fps_n_ = 0;
    PipelineBuilder builder_;  // last: its threads end before anything they use goes
};

static bool GraphicsOk(HRESULT hr, const char* operation) {
    if (SUCCEEDED(hr)) return true;
    LOGE("d3d12: %s failed (%08lX)", operation, (unsigned long)hr);
    return false;
}

bool D3D12Backend::Init(uint32_t width, uint32_t height) {
    guest_w_ = width;
    guest_h_ = height;
    HWND hwnd = static_cast<HWND>(app::Window());
    auto failed = [] {
        logx::Flush();
        TellNoRenderer();
        return false;
    };
    if (!CreateDevice()) return failed();
    if (!CreateSwapChain(hwnd)) return failed();
    if (!CreateHeaps()) return failed();
    if (!CreateBackBufferViews()) return failed();
    if (!CreateRootSignature()) return failed();
    if (!CreateFrames()) return failed();
    if (!CreateGammaLut()) return failed();
    if (!ImGui_ImplDX12_Init(dev_.Get(), kFrames, DXGI_FORMAT_B8G8R8A8_UNORM, ui_heap_.Get(),
                        ui_heap_->GetCPUDescriptorHandleForHeapStart(), ui_heap_->GetGPUDescriptorHandleForHeapStart())) {
        LOGE("d3d12: UI initialization failed");
        return failed();
    }
    builder_.Start(dev_.Get(), root_.Get());
    LoadSettings();
    PreparePipelines();
    // the passes any frame can need: copies of a target, blended ones, depth copies
    for (UINT samples : {1u, samples_}) {
        for (bool over : {false, true}) EnsureBlitPipeline(kBgra, over, samples);
        EnsureDepthCopyPipeline(samples, false);
    }
    Begin();
    LOGI("d3d12: %ux%u guest, %ux%u window, render scale %.3f", width, height, bb_w_, bb_h_, scale_);
    return true;
}

bool D3D12Backend::CreateDevice() {
    if (GetEnvironmentVariableW(L"XBE_D3D12_DEBUG", nullptr, 0)) {
        ComPtr<ID3D12Debug> dbg;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) dbg->EnableDebugLayer();
    }
    EnableDred();
    if (HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_)); FAILED(hr)) {
        LOGE("d3d12: no DXGI factory: %08lX", (unsigned long)hr);
        return false;
    }
    // dedicated GPU first on hybrid laptops
    ComPtr<IDXGIFactory6> f6;
    ComPtr<IDXGIAdapter1> adapter;
    if (SUCCEEDED(factory_.As(&f6))) {
        UINT nth = 0;
#ifdef FS2_STABILITY_TESTS
        // The n-th card by performance: 1 is a hybrid laptop's integrated one.
        if (const char* v = std::getenv("FS2_TEST_ADAPTER")) nth = UINT(std::atoi(v));
#endif
        f6->EnumAdapterByGpuPreference(nth, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    }
#ifdef FS2_STABILITY_TESTS
    static const bool none = std::getenv("FS2_TEST_NO_DEVICE") != nullptr;
#else
    constexpr bool none = false;
#endif
    auto make = [&](IDXGIAdapter1* a) {
        return none ? E_FAIL : D3D12CreateDevice(a, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev_));
    };
    if (HRESULT first = make(adapter.Get()); FAILED(first)) {
        DXGI_ADAPTER_DESC1 fd{};
        if (adapter) adapter->GetDesc1(&fd);
        adapter = nullptr;
        if (HRESULT hr = make(nullptr); FAILED(hr)) {
            LOGE("d3d12: no device: %08lX on %ls, %08lX on the default adapter", (unsigned long)first,
                 fd.Description[0] ? fd.Description : L"(no adapter)", (unsigned long)hr);
            return false;
        }
    }
    DXGI_ADAPTER_DESC1 ad{};
    if (adapter) adapter->GetDesc1(&ad);
    app::video::vendor=ad.VendorId;
    // Warm the decoder during startup so the first logo frame is ready on time.
    warmedMovie_ = kernel::startupMovie ? kernel::startupMovie : kernel::introMovie;
    if (warmedMovie_) movieStream_ = std::make_unique<MovieStream>(*warmedMovie_);
    LOGR("D3D12 adapter: %ls", adapter ? ad.Description : L"default");
    LARGE_INTEGER driver{};
    if (adapter && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)))
        health::Note(health::graphics, "%ls, driver %u.%u.%u.%u", ad.Description, HIWORD(driver.HighPart), LOWORD(driver.HighPart),
                     HIWORD(driver.LowPart), LOWORD(driver.LowPart));
    else health::Note(health::graphics, "%ls", adapter ? ad.Description : L"default");
    D3D12_FEATURE_DATA_D3D12_OPTIONS opt{};
    dev_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opt, sizeof(opt));
    LOGR("D3D12 tiers: resource binding %d, resource heap %d", int(opt.ResourceBindingTier), int(opt.ResourceHeapTier));
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!GraphicsOk(dev_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_)), "CreateCommandQueue")) return false;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
    if (FAILED(dev_->CreateCommandQueue(&qd, IID_PPV_ARGS(&show_.queue)))) {
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        LOGR("d3d12: no high priority queue for pictures");
        if (!GraphicsOk(dev_->CreateCommandQueue(&qd, IID_PPV_ARGS(&show_.queue)), "present queue")) return false;
    }
    ComPtr<IDXGIFactory5> f5;
    BOOL tear = FALSE;
    if (SUCCEEDED(factory_.As(&f5))) f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof(tear));
    tearing_ = tear;
    return true;
}

bool D3D12Backend::CreateSwapChain(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    bb_w_ = std::max<LONG>(rc.right - rc.left, 1);
    bb_h_ = std::max<LONG>(rc.bottom - rc.top, 1);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = bb_w_;
    sd.Height = bb_h_;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kFrames;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    ComPtr<IDXGISwapChain1> sc1;
    if (HRESULT hr = factory_->CreateSwapChainForHwnd(show_.queue.Get(), hwnd, &sd, nullptr, nullptr, &sc1); FAILED(hr)) {
        LOGE("d3d12: no swap chain: %08lX", (unsigned long)hr);
        return false;
    }
    factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    return GraphicsOk(sc1.As(&swap_), "swap chain interface");
}

uint32_t D3D12Backend::CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE t, uint32_t n, bool visible,
                                  ComPtr<ID3D12DescriptorHeap>& out) {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = t;
    hd.NumDescriptors = n;
    hd.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (!GraphicsOk(dev_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&out)), "CreateDescriptorHeap")) return 0;
    return dev_->GetDescriptorHandleIncrementSize(t);
}

bool D3D12Backend::CreateBackBufferViews() {
    for (int i = 0; i < kFrames; i++) {
        if (!GraphicsOk(swap_->GetBuffer(i, IID_PPV_ARGS(&bb_[i])), "GetBuffer")) return false;
        dev_->CreateRenderTargetView(bb_[i].Get(), nullptr, Cpu(rtv_heap_.Get(), kRtvCount + i, rtv_inc_));
    }
    return true;
}

bool D3D12Backend::CreateHeaps() {
    srv_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvCount + kFrames * kShowSrvs, true, srv_heap_);
    smp_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerCount, true, smp_heap_);
    rtv_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvCount + kFrames, false, rtv_heap_);
    dsv_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kDsvCount, false, dsv_heap_);
    if (!srv_inc_ || !smp_inc_ || !rtv_inc_ || !dsv_inc_ ||
        !CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, true, ui_heap_)) return false;
    for (uint32_t i = kRtvCount; i-- > 0;) free_rtv_.push_back(i);
    for (uint32_t i = kDsvCount; i-- > 0;) free_dsv_.push_back(i);
    return true;
}

bool D3D12Backend::CreateRootSignature() {
    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = kTableViews;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    ranges[1].NumDescriptors = 4;
    D3D12_ROOT_PARAMETER params[5] = {};
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;  // b2: constants a frame before
    params[4].Descriptor.ShaderRegister = 2;
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1;
    for (int i = 0; i < 2; i++) {
        params[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2 + i].DescriptorTable.NumDescriptorRanges = 1;
        params[2 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
        params[2 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 5;
    rsd.pParameters = params;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> rs;
    ComPtr<ID3DBlob> err;
    if (!GraphicsOk(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rs, &err), "serialize root signature")) return false;
    return GraphicsOk(dev_->CreateRootSignature(0, rs->GetBufferPointer(), rs->GetBufferSize(),
                                               IID_PPV_ARGS(&root_)), "CreateRootSignature");
}

bool D3D12Backend::CreateFrames() {
    for (auto& f : frames_) {
        if (!GraphicsOk(dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.alloc)), "CreateCommandAllocator")) return false;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bd = BufferDesc(kUploadSize);
        if (!GraphicsOk(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      IID_PPV_ARGS(&f.upload)), "frame upload buffer")) return false;
        if (!GraphicsOk(f.upload->Map(0, nullptr, reinterpret_cast<void**>(&f.map)), "Map")) return false;
    }
    if (!GraphicsOk(dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence")) return false;
    drawing_ = fence_;
    for (auto& f : show_.frames) {
        if (!GraphicsOk(dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.alloc)), "CreateCommandAllocator")) return false;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bd = BufferDesc(kShowUpload);
        if (!GraphicsOk(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      IID_PPV_ARGS(&f.upload)), "present upload buffer")) return false;
        if (!GraphicsOk(f.upload->Map(0, nullptr, reinterpret_cast<void**>(&f.map)), "Map")) return false;
    }
    if (!GraphicsOk(dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&show_.fence)), "CreateFence")) return false;
    if (!GraphicsOk(dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, show_.frames[0].alloc.Get(), nullptr,
                                            IID_PPV_ARGS(&show_.cl)), "CreateCommandList")) return false;
    show_.cl->Close();
    // the GPU's time for a frame; without it a slow one is not noticed
    D3D12_QUERY_HEAP_DESC sd{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kFrames * 4, 0};
    D3D12_HEAP_PROPERTIES rp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC rd = BufferDesc(kFrames * 4 * sizeof(uint64_t));
    bool timed = SUCCEEDED(queue_->GetTimestampFrequency(&stamp_hz_));
    for (int i = 0; i < 2 && timed; i++) {
        void* stamps = nullptr;
        timed = SUCCEEDED(dev_->CreateCommittedResource(&rp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                        nullptr, IID_PPV_ARGS(&stamp_rb_[i]))) &&
                SUCCEEDED(stamp_rb_[i]->Map(0, nullptr, &stamps));
        stamps_[i] = static_cast<const uint64_t*>(stamps);
    }
    if (!timed || FAILED(dev_->CreateQueryHeap(&sd, IID_PPV_ARGS(&stamp_heap_)))) stamp_heap_.Reset();
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_) {
        LOGE("d3d12: fence event creation failed (%lu)", GetLastError());
        return false;
    }
    return GraphicsOk(dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames_[0].alloc.Get(),
                                             nullptr, IID_PPV_ARGS(&cl_)), "CreateCommandList");
}

// gamma ramp as a 256 x 1 lookup
bool D3D12Backend::CreateGammaLut() {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_B8G8R8A8_UNORM, 256, 1);
    return GraphicsOk(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST,
                                                   nullptr, IID_PPV_ARGS(&lut_)), "gamma lookup texture");
}

void D3D12Backend::LoadSettings() {
    scale_ = app::RenderScale(guest_h_);
    ext_ = g_extension.get();
    wide_frame_ = WideFrame();
    app::video::sampleMask = 0;
    for (UINT count : {2u, 4u, 8u}) {
        auto supports = [&](DXGI_FORMAT format) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q{};
            q.Format = format;
            q.SampleCount = count;
            return SUCCEEDED(dev_->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) &&
                   q.NumQualityLevels > 0;
        };
        if (!ext_ && supports(kBgra) && supports(DXGI_FORMAT_D24_UNORM_S8_UINT))
            app::video::sampleMask |= count;
    }
    samples_ = RequestedSamples();
    LOGR("AA: %s, MSAA support mask %u", app::video::AaName(app::Get()).c_str(), app::video::sampleMask);
    if (ext_) {
        ext_->Settings();
        ext_->Reset(*this);
    }
}

void D3D12Backend::Begin() {
    ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get(), smp_heap_.Get()};
    cl_->SetDescriptorHeaps(2, heaps);
    cl_->SetGraphicsRootSignature(root_.Get());
    bound_rt_ = bound_ds_ = nullptr;
}

void D3D12Backend::Submit(bool wait) {
    cl_->Close();
    ID3D12CommandList* lists[] = {cl_.Get()};
    if (!showing_ && shown_wait_) {
        queue_->Wait(show_.fence.Get(), shown_wait_);
        shown_wait_ = 0;
    }
    queue_->ExecuteCommandLists(1, lists);
    queue_->Signal(fence_.Get(), ++fence_value_);
    Frame& f = CurrentFrame();
    f.fence = fence_value_;
    if (wait) {
        ring_resets_++;
        WaitFence(fence_value_);
        f.alloc->Reset();
        f.garbage.clear();
        f.used = 0;
        RewindViews();
        cl_->Reset(f.alloc.Get(), nullptr);
        Begin();
    }
}

// the GPU is done with everything so far: the reports it counted can be read now, not only at present
void D3D12Backend::Flush() {
    Submit(true);
    DeliverReports();
}

void D3D12Backend::WaitFence(uint64_t value) {
    const auto from = PerfClock::now();
    fence_->SetEventOnCompletion(value, event_);
    WaitForSingleObject(event_, INFINITE);
    waited_ms_ += PerfMs(from);
}

int D3D12Backend::Behind() {
    const uint64_t done = fence_->GetCompletedValue();
    int n = 0;
    for (uint64_t k = 1; k < kFrames && k <= frame_; k++) n += frames_[(frame_ - k) % kFrames].fence > done;
    return n;
}

// every picture handed over has gone up
void D3D12Backend::WaitShown() {
    show_.fence->SetEventOnCompletion(show_.fence_value, event_);
    WaitForSingleObject(event_, INFINITE);
}

void D3D12Backend::SetFullViewport(uint32_t w, uint32_t h) {
    D3D12_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
    D3D12_RECT scissor{0, 0, LONG(w), LONG(h)};
    cl_->RSSetViewports(1, &vp);
    cl_->RSSetScissorRects(1, &scissor);
}

// one w x h colour target for a Blit, the draw's bound targets forgotten
void D3D12Backend::SetBlitTarget(D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint32_t w, uint32_t h) {
    cl_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    SetFullViewport(w, h);
}

D3D12Backend::Alloc D3D12Backend::Upload(uint64_t size, uint64_t align) {
    Frame& f = CurrentFrame();
    g_perf.upload += size;
    uint64_t o = (f.used + align - 1) & ~(align - 1);
    if (o + size <= upload_size_) {
        f.used = o + size;
        return {f.upload.Get(), o, f.map + o, f.upload->GetGPUVirtualAddress() + o};
    }
    // too big for the ring: a buffer of its own, released with the frame
    g_perf.overflow++;
    ComPtr<ID3D12Resource> r;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
    constexpr uint64_t kOwnAlign = 0x10000;  // a committed buffer's size granularity
    D3D12_RESOURCE_DESC bd = BufferDesc((size + kOwnAlign - 1) & ~(kOwnAlign - 1));
    dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                  IID_PPV_ARGS(&r));
    uint8_t* p = nullptr;
    r->Map(0, nullptr, reinterpret_cast<void**>(&p));
    f.garbage.push_back(r);
    return {r.Get(), 0, p, r->GetGPUVirtualAddress()};
}

// the frame's descriptors start over, and with them the view sets made from them
void D3D12Backend::RewindViews() {
    CurrentFrame().srv = 0;
    view_sets_.clear();
}

// Slots for a whole table of the root signature. The caller fills the first `used` views and the rest are null here.
// Resource binding tier 1 (Intel Haswell, HD 4600) needs every view of a bound table filled, read or not. A slot left
// alone holds whatever was there before, and the GPU may hang on it (upstream report 1673).
uint32_t D3D12Backend::AllocViewTable(uint32_t used) {
    Frame& f = CurrentFrame();
    const uint32_t per = srv_per_;
    if (f.srv + kTableViews > per) {
        LOG_FIRST(4, "d3d12: descriptor ring wrapped within a frame");
        RewindViews();
    }
    uint32_t slot = srv_base_ + uint32_t(frame_ % kFrames) * per + f.srv;
    f.srv += kTableViews;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = kBgra;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    for (uint32_t i = used; i < kTableViews; i++)
        dev_->CreateShaderResourceView(nullptr, &sv, Cpu(srv_heap_.Get(), slot + i, srv_inc_));
    return slot;
}

void D3D12Backend::Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES want) {
    if (cur == want) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = cur;
    b.Transition.StateAfter = want;
    cl_->ResourceBarrier(1, &b);
    cur = want;
}

// a resized target gives back its view and its resources
void D3D12Backend::ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it) {
    if (bound_rt_ == &it->second || bound_ds_ == &it->second) bound_rt_ = bound_ds_ = nullptr;
    (it->second.depth ? free_dsv_ : free_rtv_).push_back(it->second.view);
    CurrentFrame().garbage.push_back(it->second.res);
    if (it->second.ms) CurrentFrame().garbage.push_back(it->second.ms);
    if (it->second.resolve_view != ~0u) free_dsv_.push_back(it->second.resolve_view);
    if (it->second.fb) CurrentFrame().garbage.push_back(it->second.fb);
    if (it->second.half) CurrentFrame().garbage.push_back(it->second.half);
    if (main_ds_ == &it->second) main_ds_ = nullptr;
    targets_.erase(it);
}

// The title's glow is the frame shrunk to a half, a quarter and an eighth in 16 bit colour, the last laid back over it.
// These are the first two: only the next one reads them. The last is seen, as is anything else the title draws off
// screen (shadow maps, the editors' pages), and keeps the render scale.
bool D3D12Backend::GlowSurface(const Surface& s, uint32_t gw, uint32_t gh) const {
    TextureDesc d;
    if (!Describe(s.header, d) || !d.linear || Format(d.format).depth || Format(d.format).bits != 16) return false;
    const bool half = gw * 2 == guest_w_ && gh * 2 == guest_h_, quarter = gw * 4 == guest_w_ && gh * 4 == guest_h_;
    return (half || quarter) && !scenes_.count(mem::VirtualFromPhysical(s.data));
}

// the host texture of a new target, at render scale or the extension's
bool D3D12Backend::CreateTargetResource(Target& t, const Surface& s) {
    float sc = scale_;
    if (!t.depth && !ext_ && GlowSurface(s, t.gw, t.gh)) sc = GlowScale(sc);
    if (ext_) ext_->MakeTarget(s, t.depth, t.gw, t.gh, sc, t.fmt);
    const bool frame = t.gw == guest_w_ && t.gh == guest_h_;
    auto size = RasterDimensions(t.gw, t.gh, sc, frame && wide_frame_);
    t.w = size.w;
    t.h = size.h;
    if (frame && !t.depth) LOG_FIRST(6, "display: %ux%u guest rendered at %ux%u", t.gw, t.gh, t.w, t.h);
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_UNKNOWN, t.w, t.h);
    D3D12_CLEAR_VALUE cv{};
    if (t.depth) {
        td.Format = DXGI_FORMAT_R24G8_TYPELESS;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        cv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        cv.DepthStencil.Depth = 1;
        t.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    } else {
        td.Format = t.fmt;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        cv.Format = td.Format;
        t.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
    // Match full-size color and depth surfaces. Small shadow maps and post effects stay single-sampled.
    if (samples_ > 1 && frame) {
        td.SampleDesc.Count = samples_;
        t.ms_state = t.state;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, t.ms_state, &cv,
                                                  IID_PPV_ARGS(&t.ms)))) {
            LOGE("AA: could not allocate %ux MSAA surface", samples_);
            up_failed_ = true;
            return false;
        }
        t.samples = samples_;
        t.ms_dirty = true;
        td.SampleDesc.Count = 1;
    }
    bool allocated = SUCCEEDED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, t.state, &cv,
                                                   IID_PPV_ARGS(&t.res)));
    if (!allocated && samples_ > 1) up_failed_ = true;
    return allocated;
}

// a view from the free pool, cleared; false when the pool is empty
bool D3D12Backend::CreateTargetView(Target& t) {
    auto& pool = t.depth ? free_dsv_ : free_rtv_;
    if (pool.empty() || (t.depth && t.ms && pool.size() < 2)) return false;
    t.view = pool.back();
    pool.pop_back();
    if (t.depth) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dev_->CreateDepthStencilView(t.res.Get(), &dv, Cpu(dsv_heap_.Get(), t.view, dsv_inc_));
        if (t.ms) {
            t.resolve_view = t.view;
            t.view = pool.back();
            pool.pop_back();
            dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
            dev_->CreateDepthStencilView(t.ms.Get(), &dv, Cpu(dsv_heap_.Get(), t.view, dsv_inc_));
        }
        float one = 1;
        cl_->ClearDepthStencilView(Cpu(dsv_heap_.Get(), t.view, dsv_inc_),
                                   D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, one, 0, 0, nullptr);
    } else {
        dev_->CreateRenderTargetView(t.ms ? t.ms.Get() : t.res.Get(), nullptr, Cpu(rtv_heap_.Get(), t.view, rtv_inc_));
        float black[4] = {0, 0, 0, 0};
        cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), t.view, rtv_inc_), black, 0, nullptr);
    }
    return true;
}

// targets_ key of a surface's colour or depth target
uint64_t TargetMapKey(uint32_t data, bool depth) { return uint64_t(data) << 1 | (depth ? 1 : 0); }

// a smaller depth surface's console size, above the address bits
constexpr int kKeyWidthShift = 34;
constexpr int kKeyHeightShift = 48;

// a smaller depth surface laid on the depth buffer's memory is a target of its own
uint64_t D3D12Backend::SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const {
    uint64_t key = TargetMapKey(data, depth);
    bool small_depth = depth && (gw != guest_w_ || gh != guest_h_);
    if (!small_depth) return key;
    return key | uint64_t(gw) << kKeyWidthShift | uint64_t(gh) << kKeyHeightShift;
}

// alt: the extension's bits of the key
D3D12Backend::TargetSlot D3D12Backend::FindTargetSlot(const Surface& s, bool depth, uint64_t alt) {
    TargetSlot slot;
    slot.data = mem::VirtualFromPhysical(s.data);
    SurfaceSize(s, slot.gw, slot.gh);
    slot.key = SizedTargetKey(slot.data, depth, slot.gw, slot.gh) | alt;
    slot.it = targets_.find(slot.key);
    slot.sized = slot.it != targets_.end() && slot.it->second.gw == slot.gw && slot.it->second.gh == slot.gh;
    return slot;
}

// the surface's target at its size, null when there is none
Target* D3D12Backend::FindTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint64_t alt = 0;
    if (ext_ && !ext_->TargetKey(s, depth, alt)) return nullptr;
    TargetSlot slot = FindTargetSlot(s, depth, alt);
    if (!slot.sized) return nullptr;
    target_used_[slot.data] = frame_;
    return &slot.it->second;
}

// the surface's target, made again at its size when that changed
Target* D3D12Backend::EnsureTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint64_t alt = 0;
    if (ext_ && !ext_->TargetKey(s, depth, alt)) return nullptr;
    TargetSlot slot = FindTargetSlot(s, depth, alt);
    target_used_[slot.data] = frame_;
    if (slot.sized) return &slot.it->second;
    if (slot.it != targets_.end()) ReleaseTarget(slot.it);
    Target t;
    t.depth = depth;
    t.gw = slot.gw;
    t.gh = slot.gh;
    if (!CreateTargetResource(t, s)) return nullptr;
    g_perf.targets++;
    // an empty pool drops the new resource with t
    if (!CreateTargetView(t)) return nullptr;
    t.data = slot.data;
    if (!Describe(s.header, t.guest)) {
        t.guest = {.data = slot.data, .format = 0x12, .width = slot.gw, .height = slot.gh, .pitch = GuestPitch(slot.gw),
                   .linear = true};
    }
    t.bytes = GuestPitch(slot.gw) * slot.gh;
    if (!depth && !Linear32(t)) {
        t.bytes = LevelSize(t.guest, 0);
        LOG_FIRST(8, "d3d12: target %08X is %s %ux%u%s in guest memory", t.data, Format(t.guest.format).name, slot.gw,
                  slot.gh, t.guest.linear ? "" : " swizzled");
    }
    if (depth) t.bytes = slot.gw * slot.gh * 4;
    t.epoch = DirtyEpoch(slot.data);
    t.sig = MemSig(slot.data, t.bytes);
    auto& ref = targets_[slot.key] = std::move(t);
    return &ref;
}

bool D3D12Backend::BindTargets(const State& s) {
    Target* rt = EnsureTarget(s.rt, false);
    Target* ds = s.rs[kRsZEnable] || s.rs[kRsStencilEnable] ? EnsureTarget(s.zs, true) : nullptr;
    // drawn with a depth buffer of its size, it is a scene and no blur: made again at render scale to go with it
    if (rt && ds && rt->w != ds->w && rt->gw == ds->gw && rt->gh == ds->gh && !ext_ && GlowSurface(s.rt, rt->gw, rt->gh)) {
        scenes_.insert(rt->data);
        ReleaseTarget(FindTargetSlot(s.rt, false, 0).it);
        rt = EnsureTarget(s.rt, false);
    }
    if (rt && ds && (rt->w != ds->w || rt->h != ds->h || rt->samples != ds->samples)) ds = nullptr;
    if (!rt && !ds) return false;
    if (rt) {
        if (LatchCpuWrite(*rt)) UploadTarget(*rt, s.rt);
        RasterTarget(*rt);
        rt->drawn = true;
    }
    if (ds) {
        RasterTarget(*ds);
        ds->drawn = true;
    }
    // the back buffer under temporal anti-aliasing: motion and reactive targets of its size beside it, cleared once a
    // frame (an interpolated frame is a frame of its own)
    bool mv = UpActive() && IsMain(rt) && EnsureAux(mv_, DXGI_FORMAT_R16G16_FLOAT, rt->w, rt->h, true, false) &&
              EnsureAux(mask_, DXGI_FORMAT_R8_UNORM, rt->w, rt->h, true, false);
    if (mv) {
        Transition(mv_.res.Get(), mv_.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        Transition(mask_.res.Get(), mask_.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        uint64_t frame = aux_id_;
        if (aux_frame_ != frame) {
            float zero[4] = {};
            cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), mv_.rtv, rtv_inc_), zero, 0, nullptr);
            cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), mask_.rtv, rtv_inc_), zero, 0, nullptr);
            aux_frame_ = frame;
        }
        if (ds) main_ds_ = ds;
    }
    if (rt != bound_rt_ || ds != bound_ds_ || mv != motion_draw_) {
        D3D12_CPU_DESCRIPTOR_HANDLE rh[3] = {rt ? Cpu(rtv_heap_.Get(), rt->view, rtv_inc_) : D3D12_CPU_DESCRIPTOR_HANDLE{}};
        if (mv) {
            rh[1] = Cpu(rtv_heap_.Get(), mv_.rtv, rtv_inc_);
            rh[2] = Cpu(rtv_heap_.Get(), mask_.rtv, rtv_inc_);
        }
        D3D12_CPU_DESCRIPTOR_HANDLE dh = ds ? Cpu(dsv_heap_.Get(), ds->view, dsv_inc_) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        cl_->OMSetRenderTargets(rt ? (mv ? 3 : 1) : 0, rt ? rh : nullptr, FALSE, ds ? &dh : nullptr);
        bound_rt_ = rt;
        bound_ds_ = ds;
    }
    motion_draw_ = mv;
    return true;
}

constexpr uint64_t kDepthCopyKey = ~0ull;  // DepthCopy's pipeline in blit_psos_

// DepthCopy's pipeline, kept in blit_psos_: writes depth only, always passing; null when it can't be made
ID3D12PipelineState* D3D12Backend::EnsureDepthCopyPipeline(UINT samples, bool resolve) {
    auto& pso = blit_psos_[kDepthCopyKey - 2 * samples - resolve];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(kDepthHlsl, "vs", "vs_5_0", h);
    static const char* resolveDepth = R"(
        Texture2DMS<float> depth : register(t0);
        float psmain(float4 p : SV_Position) : SV_Depth { return depth.Load(int2(p.xy), 0); }
    )";
    ID3DBlob* ps = Compile(resolve ? resolveDepth : kDepthHlsl, "psmain", "ps_5_0", h);
    if (!vs || !ps) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature = root_.Get();
    p.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    p.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    p.SampleMask = UINT_MAX;
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    p.RasterizerState.DepthClipEnable = TRUE;
    p.DepthStencilState.DepthEnable = TRUE;
    p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
    p.SampleDesc.Count = samples;
    if (FAILED(dev_->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

// src's depth drawn into dst's depth buffer
void D3D12Backend::DrawDepthCopy(Target& src, Target& dst, ID3D12PipelineState* pso) {
    if (cap_) fprintf(cap_, "%04u depth copy %08X to %08X\n", cap_i_++, src.data, dst.data);
    Transition(src.res.Get(), src.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    RasterTarget(dst);
    D3D12_CPU_DESCRIPTOR_HANDLE dh = Cpu(dsv_heap_.Get(), dst.view, dsv_inc_);
    cl_->OMSetRenderTargets(0, nullptr, FALSE, &dh);
    SetFullViewport(dst.w, dst.h);
    uint32_t slot = AllocViewTable(1);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(src.res.Get(), &sv, Cpu(srv_heap_.Get(), slot, srv_inc_));
    Alloc cb = Upload(256, 256);
    DrawFullScreen(pso, cb.gpu, slot);
    dst.drawn = true;
    bound_rt_ = bound_ds_ = nullptr;
}

// a depth buffer drawn as colour into another depth buffer's memory: copied as depth
bool D3D12Backend::DepthCopy(const State& s) {
    TextureDesc d;
    if (!s.rt.header || !s.textures[0] || !Describe(s.textures[0], d) || Format(d.format).depth || d.cube ||
        d.depth != 1) {
        return false;
    }
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(s.rt, gw, gh);
    auto di = targets_.find(SizedTargetKey(mem::VirtualFromPhysical(s.rt.data), true, gw, gh));
    auto si = targets_.find(SizedTargetKey(d.data, true, d.width, d.height));
    if (di == targets_.end() || si == targets_.end() || di == si) return false;
    Target& dst = di->second;
    Target& src = si->second;
    ResolveSamples(src);
    ID3D12PipelineState* pso = EnsureDepthCopyPipeline(dst.samples, false);
    if (!pso) return false;
    DrawDepthCopy(src, dst, pso);
    return true;
}

// the pixels the CPU changed since the last Sync, opaque, the rest 0; t.read takes them
std::vector<uint8_t> LatchCpuChanges(Target& t) {
    std::vector<uint8_t> px(t.read.size(), 0);
    uint32_t guest_pitch = GuestPitch(t.gw);
    const uint8_t* guest = static_cast<const uint8_t*>(kernel::HostPtr(t.data));
    for (uint32_t y = 0; y < t.gh; y++) {
        for (uint32_t x = 0; x < t.gw; x++) {
            const uint8_t* c = guest + size_t(y) * guest_pitch + x * 4;
            size_t i = (size_t(y) * t.gw + x) * 4;
            if (!std::memcmp(c, &t.read[i], 4)) continue;
            std::memcpy(&t.read[i], c, 4);
            std::memcpy(&px[i], c, 3);
            px[i + 3] = 255;
        }
    }
    return px;
}

// BGRA pixels into a new w x h texture, left as a shader resource
ComPtr<ID3D12Resource> D3D12Backend::CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w,
                                                        uint32_t h) {
    ComPtr<ID3D12Resource> tex;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_B8G8R8A8_UNORM, w, h);
    dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                  IID_PPV_ARGS(&tex));
    if (!tex) return {};
    uint32_t row = UploadPitch(w * 4);
    Alloc a = Upload(uint64_t(row) * h, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    for (uint32_t y = 0; y < h; y++) std::memcpy(a.cpu + size_t(y) * row, &px[size_t(y) * pitch], w * 4);
    D3D12_TEXTURE_COPY_LOCATION dst{tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION src{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    src.PlacedFootprint.Offset = a.off;
    src.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, w, h, 1, row};
    cl_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COPY_DEST;
    Transition(tex.Get(), st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return tex;
}

// CPU pixels of a color surface into its host target, scaled
void D3D12Backend::UploadTarget(Target& t, const Surface& s) {
    g_perf.rtups++;
    TextureDesc d;
    if (!Describe(s.header, d) || Format(d.format).depth) return;
    std::vector<uint8_t> px;
    uint32_t pitch;
    // after a Sync only the pixels the CPU changed go over the picture, which stays at render scale
    bool over = !t.drawn && d.width == t.gw && d.height == t.gh && t.read.size() == size_t(t.gw) * t.gh * 4;
    if (over) {
        LOG_FIRST(4, "d3d12: CPU pixels drawn over target %08X", t.data);
        pitch = t.gw * 4;
        px = LatchCpuChanges(t);
    } else {
        DecodeLevel(d, 0, 0, static_cast<const uint8_t*>(kernel::HostPtr(d.data)), nullptr, px, pitch);
    }
    ComPtr<ID3D12Resource> tex = CreatePixelTexture(px, pitch, d.width, d.height);
    if (!tex) return;
    RasterTarget(t);
    SetBlitTarget(Cpu(rtv_heap_.Get(), t.view, rtv_inc_), t.w, t.h);
    float uv[4] = {0, 0, 1, 1};
    float mul = 1 / t.range;
    Blit(tex.Get(), kBgra, uv, {.alpha = true, .mul = mul, .rtv = t.fmt, .samples = t.samples, .over = over});
    CurrentFrame().garbage.push_back(tex);
    t.epoch = DirtyEpoch(t.data);
    t.sig = MemSig(t.data, t.bytes);
}

// samplers_ key of the full screen passes' samplers, apart from the stage samplers' hashed keys
constexpr uint64_t kBlitSamplerKey = 0xB117;

// four clamp samplers: linear at slot 0, point at slots 1 to 3
uint32_t D3D12Backend::EnsureBlitSamplers() {
    uint64_t key = kBlitSamplerKey;
    auto it = samplers_.find(key);
    uint32_t si;
    if (it == samplers_.end()) {
        if (smp_used_ + 4 > kSamplerCount) {
            samplers_.clear();
            smp_used_ = 0;
        }
        si = smp_used_;
        smp_used_ += 4;
        for (int i = 0; i < 4; i++) {
            D3D12_SAMPLER_DESC sd{};
            sd.Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sd.MaxLOD = D3D12_FLOAT32_MAX;
            dev_->CreateSampler(&sd, Cpu(smp_heap_.Get(), si + i, smp_inc_));
        }
        samplers_[key] = si;
    } else {
        si = it->second;
    }
    return si;
}

// the full screen triangle: cb at b0 and b1, views at srv_slot; without a sampler slot EnsureBlitSamplers gives it
void D3D12Backend::DrawFullScreen(ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS cb, uint32_t srv_slot,
                                  std::optional<uint32_t> sampler_slot) {
    cl_->SetPipelineState(pso);
    cl_->SetGraphicsRootConstantBufferView(0, cb);
    cl_->SetGraphicsRootConstantBufferView(1, cb);
    cl_->SetGraphicsRootDescriptorTable(2, Gpu(srv_heap_.Get(), srv_slot, srv_inc_));
    // without a slot the passes take the blit samplers, looked up at this point as they always were
    uint32_t si = sampler_slot ? *sampler_slot : EnsureBlitSamplers();
    cl_->SetGraphicsRootDescriptorTable(3, Gpu(smp_heap_.Get(), si, smp_inc_));
    cl_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl_->DrawInstanced(3, 1, 0, 0);
}

void D3D12Backend::Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], const BlitOptions& o) {
    uint32_t slot = AllocViewTable(2);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = fmt;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(src, &sv, Cpu(srv_heap_.Get(), slot, srv_inc_));
    sv.Format = kBgra;
    // only presents use the lookup, and they change it
    dev_->CreateShaderResourceView(o.gamma ? lut_.Get() : nullptr, &sv, Cpu(srv_heap_.Get(), slot + 1, srv_inc_));
    uint32_t si = EnsureBlitSamplers();
    Alloc cb = Upload(256, 256);
    float c[8] = {uvrect[0], uvrect[1], uvrect[2], uvrect[3],
                  o.gamma ? 1.0f : 0.0f, o.alpha ? 1.0f : 0.0f, float(o.taps), o.mul};
    std::memcpy(cb.cpu, c, sizeof(c));
    auto* pipeline = EnsureBlitPipeline(o.rtv, o.over, o.samples);
    if (!pipeline) {
        LOG_FIRST(1, "AA: could not create blit pipeline");
        if (o.samples > 1) up_failed_ = true;
        return;
    }
    DrawFullScreen(pipeline, cb.gpu, slot, si);
}

ID3DBlob* D3D12Backend::Compile(const std::string& src, const char* entry, const char* profile, uint64_t& hash) {
    auto t = PerfClock::now();
    bool built = false;
    ComPtr<ID3DBlob> code = builder_.Blob(src, entry, profile, hash, &built);
    if (built) {
        g_perf.compile += PerfMs(t);
        g_perf.shaders++;
    }
    return (blobs_[hash] = std::move(code)).Get();
}

// a full screen pass's pipeline: solid, no culling, one target, writing all channels; callers set the blend
D3D12_GRAPHICS_PIPELINE_STATE_DESC D3D12Backend::FullScreenPipelineDesc(ID3DBlob* vs, ID3DBlob* ps,
                                                                        DXGI_FORMAT rtv) const {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_.Get();
    d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = rtv;
    d.SampleDesc.Count = 1;
    return d;
}

ID3D12PipelineState* D3D12Backend::EnsureBlitPipeline(DXGI_FORMAT rtv, bool over, UINT samples) {
    auto& pso = blit_psos_[uint64_t(rtv) | uint64_t(over) << 32 | uint64_t(samples) << 40];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(kBlitHlsl, "vs", "vs_5_0", h);
    ID3DBlob* ps = Compile(kBlitHlsl, "psmain", "ps_5_0", h);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = FullScreenPipelineDesc(vs, ps, rtv);
    d.SampleDesc.Count = samples;
    if (over) {
        auto& blend = d.BlendState.RenderTarget[0];
        // premultiplied colour, the target keeps its alpha
        blend.BlendEnable = TRUE;
        blend.SrcBlend = D3D12_BLEND_ONE;
        blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        blend.SrcBlendAlpha = D3D12_BLEND_ZERO;
        blend.DestBlendAlpha = D3D12_BLEND_ONE;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));
    return pso.Get();
}

// Pass's pipeline for the shader, kept in blit_psos_; null when it can't be made
ID3D12PipelineState* D3D12Backend::EnsurePassPipeline(const char* hlsl, const char* entry, DXGI_FORMAT rtv,
                                                      float blend) {
    uint64_t seed = uint64_t(rtv) << 1 | (blend >= 0 ? 1 : 0);
    uint64_t source_seed = Hash(hlsl, std::strlen(hlsl), seed);
    auto& pso = blit_psos_[Hash(entry, std::strlen(entry), source_seed)];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(hlsl, "vs", "vs_5_0", h);
    ID3DBlob* ps = Compile(hlsl, entry, "ps_5_0", h);
    if (!vs || !ps) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = FullScreenPipelineDesc(vs, ps, rtv);
    if (blend >= 0) {
        auto& b = d.BlendState.RenderTarget[0];
        b.BlendEnable = TRUE;
        b.SrcBlend = b.SrcBlendAlpha = D3D12_BLEND_BLEND_FACTOR;
        b.DestBlend = b.DestBlendAlpha = D3D12_BLEND_INV_BLEND_FACTOR;
        b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

void D3D12Backend::Pass(const char* hlsl, const char* entry, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE rh,
                        uint32_t w, uint32_t h, ID3D12Resource* const src[3], const DXGI_FORMAT fmt[3],
                        const float p[8], float blend) {
    ID3D12PipelineState* pso = EnsurePassPipeline(hlsl, entry, rtv, blend);
    if (!pso) return;
    uint32_t slot = AllocViewTable(4);
    for (int i = 0; i < 4; i++) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = i < 3 && src[i] ? fmt[i] : kBgra;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        dev_->CreateShaderResourceView(i < 3 ? src[i] : nullptr, &sv, Cpu(srv_heap_.Get(), slot + i, srv_inc_));
    }
    Alloc cb = Upload(256, 256);
    std::memcpy(cb.cpu, p, 8 * sizeof(float));
    cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    SetFullViewport(w, h);
    if (blend >= 0) {
        float f[4] = {blend, blend, blend, blend};
        cl_->OMSetBlendFactor(f);
    }
    DrawFullScreen(pso, cb.gpu, slot);
    bound_rt_ = bound_ds_ = nullptr;
}

// a copy of the target to read while drawing to it
ID3D12Resource* D3D12Backend::Feedback(Target& t) {
    if (!t.fb) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC td = t.res->GetDesc();
        td.Flags = D3D12_RESOURCE_FLAG_NONE;
        t.fb_state = D3D12_RESOURCE_STATE_COPY_DEST;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, t.fb_state, nullptr,
                                                 IID_PPV_ARGS(&t.fb)))) {
            return nullptr;
        }
    }
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(t.fb.Get(), t.fb_state, D3D12_RESOURCE_STATE_COPY_DEST);
    cl_->CopyResource(t.fb.Get(), t.res.Get());
    Transition(t.fb.Get(), t.fb_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return t.fb.Get();
}

// a copy of a BGRA target at half its size, each texel the mean of four
ID3D12Resource* D3D12Backend::Halved(Target& t) {
    auto half = Shrink(t.res.Get(), t.state, t.fmt, t.w / 2, t.h / 2,
                       {.into = t.half.Get(), .into_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE});
    if (!half) return nullptr;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    Transition(half.Get(), state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return (t.half = std::move(half)).Get();
}

uint32_t SimpleState(const State& s, uint32_t method);
VertexRecipe RecipeOf(const State& s, const Assembled& a, const DrawShaders& sh);

ID3D12PipelineState* D3D12Backend::EnsurePipeline(const State& s, const Assembled& a, const DrawShaders& sh,
                                                  const PixelKey& pk, const PsoKey& k) {
    uint64_t h = Hash(&k, sizeof(k));
    auto it = psos_.find(h);
    if (it != psos_.end()) return it->second.Get();
    auto t = PerfClock::now();
    bool built = false;
    ComPtr<ID3D12PipelineState> pso = builder_.Pipeline(k, sh.vs_code, sh.ps_code, &built);
    if (built) {
        g_perf.compile += PerfMs(t);
        g_perf.psos++;
    }
    // an extension's targets have sizes and formats of their own
    if (pso && !ext_) {
        if (sh.prog) builder_.AddProgram(s.vs->hash, s.vs->program);
        PixelRecipe p;
        std::memset(&p, 0, sizeof(p));
        p.key = pk;
        if (pk.programmable) {
            const Combiners c = TakeCombiners(p.key);
            p.combiners = PipelineBuilder::CombinersHash(c);
            builder_.AddCombiners(c);
        }
        PipelineRecipe r;
        std::memset(&r, 0, sizeof(r));
        r.key = k;
        r.key.vs = r.key.ps = 0;
        r.key.samples = 0;
        if (k.zslope != 0) r.key.zslope = Bits(SimpleState(s, kMSlopeScale));
        const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
        r.frame = t->gw == guest_w_ && t->gh == guest_h_;
        if (bound_ds_ && k.zslope != 0) {
            r.depth_w = bound_ds_->gw;
            r.depth_h = bound_ds_->gh;
        }
        builder_.Learn(RecipeOf(s, a, sh), p, r);
    }
    return (psos_[h] = std::move(pso)).Get();
}

// the known pipelines for the settings as they are now
void D3D12Backend::PreparePipelines() {
    if (ext_) return;
    builder_.Prepare({.scale = scale_, .wide = wide_frame_, .motion = UpActive(), .samples = samples_,
                      .guest_w = guest_w_, .guest_h = guest_h_});
}

TexKind TextureKind(const TextureDesc& d) {
    if (d.cube) return kTexCube;
    if (d.depth > 1) return kTex3D;
    return kTex2D;
}

constexpr float kUpscaledMin = 1.01f;  // host texels per console texel past rounding: the target is upscaled
constexpr float kGlowBoxTexels = 3.0f;  // console texels across the box each wide tap averages
constexpr float kHalvedTaps = 8;        // from this many taps across, a wide draw reads a copy at half the size

// a wide tap's box, one bilinear tap for every two texels across
float WideTaps(float wide) { return std::ceil(kGlowBoxTexels * wide * 0.5f); }

ID3D12Resource* D3D12Backend::BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t, bool box,
                                                DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    D3D12_SHADER_RESOURCE_VIEW_DESC& sv = stages.sv[stage];
    if (&t == draw_ds_) return nullptr;
    bool feedback = &t == draw_rt_;
    stages.rt[stage] = true;
    info.flags |= kTexTarget;
    if (!t.depth && LatchCpuWrite(t)) {
        Surface su;
        su.header = s.textures[size_t(stage)];
        UploadTarget(t, su);
    }
    info.kind = kTex2D;
    // a pass shrinking it averages each tap over a console texel, else upscaled taps skip texels and ghost
    Target* rt = FindTarget(s.rt, false);
    float k = std::max(t.ScaleX(), t.ScaleY()) / stages.k[stage];
    if (!t.depth && box && k > kUpscaledMin && rt && rt != &t && (t.gw > rt->gw || t.gh > rt->gh)) {
        stages.wide[stage] = k;
        info.flags |= kTexWide;
    }
    if (ext_) ext_->Sampled(d, &t, 0, info);
    sv.Format = t.depth ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS : t.fmt;
    // the console reads the pixels it is about to overwrite: give the draw a copy
    ResolveSamples(t);
    if (feedback) return Feedback(t);
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (t.depth) info.shadow = ShadowDepthKind(d.format);
    info.kind = kTex2D;
    // a quarter of the taps for the same box
    if (WideTaps(stages.wide[stage]) >= kHalvedTaps && !ext_ && t.fmt == kBgra && t.w % 2 == 0 && t.h % 2 == 0) {
        if (ID3D12Resource* half = Halved(t)) {
            stages.wide[stage] /= 2;
            return half;
        }
    }
    return t.res.Get();
}

bool SameTexture(const Tex& tx, const TextureDesc& d) {
    return tx.res && tx.d.format == d.format && tx.d.width == d.width && tx.d.height == d.height &&
           tx.d.depth == d.depth && tx.d.levels == d.levels && tx.d.cube == d.cube && tx.d.pitch == d.pitch;
}

// false when the texture could not be made, its entry dropped
bool D3D12Backend::CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key) {
    g_perf.newtex++;
    if (tx.res) CurrentFrame().garbage.push_back(tx.res);
    tx = Tex{};
    tx.d = d;
    tx.fmt = HostFormat(fi.host);
    bool bc = fi.compressed;
    uint32_t w = d.width;
    uint32_t h = d.height;
    tx.levels = d.levels;
    if (bc && ((w & 3) || (h & 3))) {
        w = (w + 3) & ~3u;
        h = (h + 3) & ~3u;
        tx.levels = 1;
    }
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td{};
    td.Dimension = d.depth > 1 ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = w;
    td.Height = h;
    td.DepthOrArraySize = UINT16(d.cube ? 6 : d.depth);
    td.MipLevels = UINT16(tx.levels);
    td.Format = tx.fmt;
    td.SampleDesc.Count = 1;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&tx.res)))) {
        textures_.erase(key);
        return false;
    }
    return true;
}

void CopyLevelRows(uint8_t* out, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp, UINT rows, UINT64 row_size,
                   const std::vector<uint8_t>& px, uint32_t pitch) {
    uint32_t slices = fp.Footprint.Depth;
    size_t src_rows = pitch ? px.size() / pitch / std::max(slices, 1u) : 0;
    for (uint32_t z = 0; z < slices; z++) {
        for (uint32_t y = 0; y < rows; y++) {
            uint8_t* dst = out + (size_t(z) * rows + y) * fp.Footprint.RowPitch;
            if (y < src_rows) {
                std::memcpy(dst, &px[(size_t(z) * src_rows + y) * pitch], std::min<size_t>(pitch, row_size));
            } else {
                std::memset(dst, 0, size_t(row_size));
            }
        }
    }
}

void D3D12Backend::UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px,
                                      uint32_t pitch) {
    D3D12_RESOURCE_DESC rd = tx.res->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size;
    UINT64 bytes;
    uint32_t sub = f * tx.levels + l;
    dev_->GetCopyableFootprints(&rd, sub, 1, 0, &fp, &rows, &row_size, &bytes);
    Alloc a = Upload(bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    CopyLevelRows(a.cpu, fp, rows, row_size, px, pitch);
    fp.Offset = a.off;
    D3D12_TEXTURE_COPY_LOCATION dl{tx.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    dl.SubresourceIndex = sub;
    D3D12_TEXTURE_COPY_LOCATION sl{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    sl.PlacedFootprint = fp;
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
}

void D3D12Backend::UploadTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint8_t* p,
                                 const uint32_t* colours, bool same) {
    D3D12_RESOURCE_STATES st = same ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_DEST;
    Transition(tx.res.Get(), st, D3D12_RESOURCE_STATE_COPY_DEST);
    uint32_t faces = d.cube ? 6 : 1;
    std::vector<uint8_t> px;
    for (uint32_t f = 0; f < faces; f++) {
        for (uint32_t l = 0; l < tx.levels; l++) {
            uint32_t pitch;
            DecodeLevel(d, l, f, p, colours, px, pitch);
            if (ext_) ext_->Decoded(d, fi, f, l, px, pitch, tx.flags);
            UploadTextureLevel(tx, f, l, px, pitch);
            // Keep the guest dimensions for pixel-space UVs. Match the full Xbox boot atlas.
            if (d.format == 31 && d.width == 256 && d.height == 103 && d.levels == 1 &&
                !d.cube && d.depth == 1 && tx.fmt == DXGI_FORMAT_B8G8R8A8_UNORM) {
                tx.startupFont = app::Sha1(px) == "8a2a5384620452c0614f0cd841a43ac325c19fda";
                if (tx.startupFont && !startupAtlas_) {
                    auto path = app::ExeDir() / "resources" / "fonts" / "startup.bgra";
                    if (auto* file = _wfopen(path.c_str(), L"rb")) {
                        std::vector<uint8_t> pixels(2048 * 824 * 4);
                        bool valid = fread(pixels.data(), 1, pixels.size(), file) == pixels.size() && fgetc(file) == EOF;
                        fclose(file);
                        if (valid) {
                            startupAtlas_ = CreatePixelTexture(pixels, 2048 * 4, 2048, 824);
                            if (startupAtlas_) LOGR("Text: startup font 8x");
                        }
                    }
                }
            }
        }
    }
    Transition(tx.res.Get(), st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void FillTextureView(const Tex& tx, const TextureDesc& d, D3D12_SHADER_RESOURCE_VIEW_DESC& sv) {
    sv.Format = tx.fmt;
    if (d.cube) {
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        sv.TextureCube.MipLevels = tx.levels;
    } else if (d.depth > 1) {
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        sv.Texture3D.MipLevels = tx.levels;
    } else {
        sv.Texture2D.MipLevels = tx.levels;
    }
}

// a P8 texture's palette: its colours, their address (part of the texture's key) and their hash, all 0 without one
struct StagePalette {
    uint32_t colours[256] = {};
    uint32_t va = 0;
    uint64_t hash = 0;
};

// a P8 texture is decoded with the stage's palette: 256 colours, fewer by the size code in the top two bits
void ReadStagePalette(const State& s, int stage, const TextureDesc& d, StagePalette& palette) {
    constexpr uint32_t kFmtP8 = 0x0B;          // D3DFMT_P8
    constexpr uint32_t kPaletteCommon = 0;     // D3DPalette: Common, its top two bits the size code
    constexpr uint32_t kPaletteData = 4;       // D3DPalette: Data, physical address of the colours
    constexpr uint32_t kPaletteSizeShift = 30;
    if (d.format != kFmtP8 || !s.palettes[size_t(stage)]) return;
    uint32_t header = s.palettes[size_t(stage)];
    palette.va = mem::VirtualFromPhysical(kernel::R32(header + kPaletteData));
    uint32_t size_code = kernel::R32(header + kPaletteCommon) >> kPaletteSizeShift;
    size_t bytes = (std::size(palette.colours) >> size_code) * sizeof(uint32_t);
    std::memcpy(palette.colours, kernel::HostPtr(palette.va), bytes);
    palette.hash = Hash(palette.colours, sizeof(palette.colours));
}

// a texture in guest memory: made again when its layout changed, uploaded again when its bytes did
ID3D12Resource* D3D12Backend::BindGuestTexture(const State& s, int stage, const TextureDesc& d, const FormatInfo& fi,
                                               DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    StagePalette palette;
    ReadStagePalette(s, stage, d, palette);
    const uint64_t key = uint64_t(palette.va) << 32 | d.data;
    Tex& tx = textures_[key];
    uint32_t total = TotalSize(d);
    bool same = SameTexture(tx, d);
    if (!same && !CreateTexture(tx, d, fi, key)) return nullptr;
    // cheap change check once per frame: lock epochs plus a sample of the bytes
    if (tx.frame != presents_ + 1 || !same || tx.palette != palette.hash) {
        tx.frame = presents_ + 1;
        tx.palette = palette.hash;
        const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
        auto perf_t = PerfClock::now();
        uint64_t sig = MemSig(d.data, total) ^ DirtyEpoch(d.data) ^ palette.hash;
        g_perf.sig += PerfMs(perf_t);
        if (sig != tx.sig || !same) {
            PerfScope perf_up{g_perf.texup};
            g_perf.texups++;
            g_perf.texup_bytes += total;
            tx.sig = sig;
            UploadTexture(tx, d, fi, p, palette.va ? palette.colours : nullptr, same);
        }
    }
    FillTextureView(tx, d, stages.sv[stage]);
    if (fi.depth) info.shadow = ShadowDepthKind(d.format);
    if (ext_) ext_->Sampled(d, nullptr, tx.flags, info);
    if (tx.startupFont && stage == 0 && presents_ <= 2 && bootDeadline_ == std::chrono::steady_clock::time_point{} &&
        !std::getenv("FS2_SHOW_LOADING")) {
        bootMasked_ = true;
        bootDeadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        LOGR("Boot: hiding initial loading artwork");
    }
    return tx.startupFont && startupAtlas_ ? startupAtlas_.Get() : tx.res.Get();
}

ID3D12Resource* D3D12Backend::BindTexture(const State& s, int stage, DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    D3D12_SHADER_RESOURCE_VIEW_DESC& sv = stages.sv[stage];
    info = {};
    sv = {};
    stages.rt[stage] = false;
    stages.k[stage] = 1;
    stages.wide[stage] = 0;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sv.Texture2D.MipLevels = 1;
    TextureDesc d;
    if (!s.textures[size_t(stage)] || !Describe(s.textures[size_t(stage)], d)) return nullptr;
    if (d.format == 0x24 && d.width == 640 && d.height == 480) {
        // Both VP6 and MP4 playback draw the native video texture first.
        if (bootMasked_) {
            bootMasked_ = false;
            LOGR("Boot: first movie draw at present %llu", (unsigned long long)presents_);
        }
        auto request = kernel::movieRequest.load();
        if (request && request != moviePath_) {
            if (movieImage_) CurrentFrame().garbage.push_back(std::move(movieImage_));
            shown_wait_ = show_.fence_value;  // presents read it
            if (!movieStream_ || !warmedMovie_ || *request != *warmedMovie_)
                movieStream_ = std::make_unique<MovieStream>(*request);
            warmedMovie_.reset();
            moviePath_ = std::move(request);
            moviePlaying_ = false;
            movieFrame_ = -1;
            movieUploads_ = 0;
            movieTime_ = 0;
        }
        if (request || moviePath_) movieSeen_ = presents_;
    }
    const FormatInfo& fi = Format(d.format);
    info.kind = TextureKind(d);
    info.rect = d.linear;

    // rendered by the GPU: sample the target itself; DXT data loaded over a target's memory is not it
    uint64_t alt = 0;
    bool box = true;
    if (ext_) ext_->Sample(d.data, fi.depth, stage, alt, stages.k[stage], box);
    auto tit = targets_.find(SizedTargetKey(d.data, fi.depth, d.width, d.height) | alt);
    if (tit != targets_.end() && !d.cube && d.depth == 1 && !fi.compressed) {
        return BindTargetTexture(s, stage, d, tit->second, box, stages);
    }
    return BindGuestTexture(s, stage, d, fi, stages);
}

// D3DTEXF: 1 point, 2 linear, 3 anisotropic
constexpr uint32_t kTexfLinear = 2;
constexpr uint32_t kTexfAnisotropic = 3;
// D3DTADDRESS values the samplers test
constexpr uint32_t kTaddressWrap = 1;
constexpr uint32_t kTaddressClamp = 3;

D3D12_SAMPLER_DESC StageSampler(const State& s, int i, const DrawTextures& stages, bool clamp, uint32_t aniso) {
    D3D12_SAMPLER_DESC sd = {};
    const auto& t = s.tss[size_t(i)];
    uint32_t mag = t[kTssMagFilter];
    uint32_t min = t[kTssMinFilter];
    uint32_t mip = t[kTssMipFilter];
    auto lin = [](uint32_t f) { return f >= kTexfLinear; };
    D3D12_FILTER_TYPE fmin = lin(min) ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
    D3D12_FILTER_TYPE fmag = lin(mag) ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
    D3D12_FILTER_TYPE fmip = mip == kTexfLinear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
    sd.Filter = D3D12_FILTER(fmin << 4 | fmag << 2 | fmip);
    bool anisotropic = min == kTexfAnisotropic || mag == kTexfAnisotropic;
    uint32_t an = anisotropic ? std::max<uint32_t>(t[kTssMaxAnisotropy], 1) : 1;
    // forced only where the title filters across mip levels and the texture has them
    if (aniso && lin(min) && mip && stages.sv[i].Texture2D.MipLevels > 1 && !stages.info[i].shadow) an = aniso;
    if (an > 1) {
        sd.Filter = D3D12_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = std::min<uint32_t>(an, 16);
    }
    // clamp: the draw's coordinates all lie in 0..1 (UnitTexcoords), so wrap is read as clamp
    sd.AddressU = Address(clamp && t[kTssAddressU] == kTaddressWrap ? kTaddressClamp : t[kTssAddressU]);
    sd.AddressV = Address(clamp && t[kTssAddressV] == kTaddressWrap ? kTaddressClamp : t[kTssAddressV]);
    sd.AddressW = Address(t[kTssAddressW]);
    sd.MipLODBias = Bits(t[kTssMipLodBias]);
    sd.MinLOD = float(t[kTssMaxMipLevel]);
    sd.MaxLOD = mip ? D3D12_FLOAT32_MAX : sd.MinLOD;
    Color(t[kTssBorderColor], sd.BorderColor);
    if (stages.info[i].shadow) {
        // the console tests texel OP r, D3D12 tests r OP texel
        static const uint8_t swap[8] = {0, 4, 2, 6, 1, 5, 3, 7};
        sd.Filter = lin(min) || lin(mag) ? D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT
                                         : D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        sd.ComparisonFunc = D3D12_COMPARISON_FUNC(swap[Cmp(s.rs[kRsShadowFunc]) - 1] + 1);
        sd.MaxAnisotropy = 0;
    }
    return sd;
}

uint32_t D3D12Backend::EnsureStageSamplers(const State& s, const DrawTextures& stages, bool clamp) {
    D3D12_SAMPLER_DESC sd[4];
    uint32_t aniso = app::Get().aniso;
    for (int i = 0; i < 4; i++) sd[i] = StageSampler(s, i, stages, clamp, aniso);
    uint64_t key = Hash(sd, sizeof(sd));
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    if (smp_used_ + 4 > kSamplerCount) {
        samplers_.clear();
        smp_used_ = 0;
    }
    uint32_t base = smp_used_;
    smp_used_ += 4;
    for (int i = 0; i < 4; i++) dev_->CreateSampler(&sd[i], Cpu(smp_heap_.Get(), base + i, smp_inc_));
    samplers_[key] = base;
    return base;
}

uint32_t SimpleState(const State& s, uint32_t method) {
    return s.simple[method >> 2];
}

constexpr uint32_t kQuadVertices = 6;  // a quad drawn as two triangles

DrawShaders ClassifyShaders(const State& s, const Assembled& a, uint32_t count) {
    DrawShaders sh;
    // a shader made from a declaration alone (no program) is the fixed function pipeline on those inputs
    sh.prog = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    // up to a quad with no depth test: it may be a pass over the whole target, see QuadHlsl; points never are
    bool points = a.topology == Topology::Points;
    sh.quad = count <= kQuadVertices && !s.rs[kRsZEnable] && !points;
    sh.fixed_transform = !sh.prog && !a.pretransformed;
    if (!sh.prog) sh.fk = MakeFixedKey(s);
    return sh;
}

// the program's hash is cached in the guest shader object
void EnsureProgramHash(const State& s) {
    if (!s.vs->hash) s.vs->hash = ProgramHash(s.vs->program);
}

// vertex shader cache key salts
constexpr uint64_t kDeclarationSalt = 0x10000;    // fixed function seed, above the 16 bit register mask
constexpr uint64_t kPretransformedSalt = 0x5A5A;  // screen space fixed function vertices, apart from untransformed
constexpr uint64_t kQuadSalt = 0xC3C30000;        // the QuadHlsl variant, apart from the plain shader

uint64_t VertexKey(const State& s, const Assembled& a, const DrawShaders& sh) {
    uint64_t seed = sh.prog ? s.vs->hash ^ a.regs : Hash(&s.vs_handle, 4, a.regs | kDeclarationSalt);
    uint64_t vkey = Hash(&a.decode, 8, seed);
    if (!sh.prog && a.pretransformed) vkey ^= kPretransformedSalt;
    if (sh.quad) vkey ^= kQuadSalt;
    if (sh.motion) vkey ^= 0x3C3C000000000000ull;
    if (!sh.prog) vkey = Hash(&sh.fk, sizeof(sh.fk), vkey);
    return vkey;
}

VertexRecipe RecipeOf(const State& s, const Assembled& a, const DrawShaders& sh) {
    VertexRecipe r;
    std::memset(&r, 0, sizeof(r));
    r.program = sh.prog ? s.vs->hash : 0;
    r.decode = a.decode;
    r.regs = a.regs;
    r.quad = sh.quad;
    r.motion = sh.prog && sh.motion;
    r.pretransformed = !sh.prog && a.pretransformed;
    if (!sh.prog) r.fixed = sh.fk;
    return r;
}

std::string VertexHlsl(const State& s, const Assembled& a, const DrawShaders& sh) {
    static const std::vector<uint32_t> none;
    return VertexHlsl(RecipeOf(s, a, sh), sh.prog ? s.vs->program : none);
}

// sets sh.vh and sh.vs_code, compiling the shader on a cache miss
void D3D12Backend::EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh) {
    auto vit = shader_src_.find(sh.vkey);
    if (vit != shader_src_.end()) {
        sh.vs_code = blobs_[vit->second].Get();
        sh.vh = vit->second;
        return;
    }
    sh.vs_code = Compile(VertexHlsl(s, a, sh), "main", "vs_5_0", sh.vh);
    shader_src_[sh.vkey] = sh.vh;
}

bool D3D12Backend::BindStageTexturesAndTargets(const State& s, DrawTextures& stages) {
    auto perf_t = PerfClock::now();
    draw_rt_ = bound_rt_;
    draw_ds_ = bound_ds_;
    for (int i = 0; i < 4; i++) stages.res[i] = BindTexture(s, i, stages);
    g_perf.bind += PerfMs(perf_t);
    // textures may have recorded copies that unbound the targets
    return BindTargets(s);
}

constexpr uint64_t kPixelKeySalt = 0x9E3779B97F4A7C15ull;

// sets sh.ph and sh.ps_code, compiling the shader on a cache miss
void D3D12Backend::EnsurePixelShader(const PixelKey& pk, DrawShaders& sh) {
    // pixel shaders share the map with vertex shaders, the salt keeps their keys apart
    auto pit = shader_src_.find(sh.pkey ^ kPixelKeySalt);
    if (pit != shader_src_.end()) {
        sh.ps_code = blobs_[pit->second].Get();
        sh.ph = pit->second;
        return;
    }
    sh.ps_code = Compile(PixelHlsl(pk), "main", "ps_5_0", sh.ph);
    shader_src_[sh.pkey ^ kPixelKeySalt] = sh.ph;
}

void KeyBlend(const State& s, PsoKey& k) {
    k.blend = SimpleState(s, kMBlendEnable) != 0;
    if (k.blend) {
        k.src = SimpleState(s, kMSrcBlend);
        k.dst = SimpleState(s, kMDestBlend);
        k.op = SimpleState(s, kMBlendOp);
    }
    uint32_t cw = SimpleState(s, kMColorWriteEnable);
    // console ARGB bytes to D3D12 RGBA bits
    k.wmask = ((cw >> 16) & 1) | ((cw >> 8) & 1) << 1 | (cw & 1) << 2 | ((cw >> 24) & 1) << 3;
}

constexpr float kDepth24Max = 16777215.0f;  // 2^24 minus 1: a 24 bit depth buffer's units per 1.0

void D3D12Backend::KeyDepthStencil(const State& s, const Assembled& a, PsoKey& k) {
    k.zen = s.rs[kRsZEnable] != 0;
    if (k.zen) {
        k.zwrite = SimpleState(s, kMZWriteEnable) != 0;
        k.zfunc = SimpleState(s, kMZFunc);
    }
    k.sten = s.rs[kRsStencilEnable] != 0;
    if (k.sten) {
        k.sfunc = SimpleState(s, kMStencilFunc);
        k.smask = SimpleState(s, kMStencilMask) & 0xFF;
        k.swmask = SimpleState(s, kMStencilWriteMask) & 0xFF;
        k.sfail = s.rs[kRsStencilFail];
        k.szfail = SimpleState(s, kMStencilZFail);
        k.spass = SimpleState(s, kMStencilPass);
    }
    // polygon offset: bias in depth buffer units, the target is always 24 bit; the slope is per console pixel,
    // and an upscaled target's pixels are smaller
    if (a.topology == Topology::Triangles && SimpleState(s, kMSolidOffsetEnable)) {
        k.zbias = int32_t(std::lround(Bits(SimpleState(s, kMDepthOffset)) * kDepth24Max / s.zscale));
        k.zslope = Bits(SimpleState(s, kMSlopeScale)) * (bound_ds_ ? float(bound_ds_->w) / bound_ds_->gw : 1.0f);
    }
}

void KeyRasterizer(const State& s, const Assembled& a, PsoKey& k) {
    uint32_t cull = s.rs[kRsCullMode];
    k.cull = cull != 0 && a.topology == Topology::Triangles;
    k.ccw = cull == kCullCw;  // culling clockwise leaves counter clockwise as the front
    k.fill = s.rs[kRsFillMode];
}

void D3D12Backend::BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k) {
    std::memset(&k, 0, sizeof(k));
    k.vs = vh;
    k.ps = ph;
    k.regs = a.regs;
    for (int r = 0; r < 16; r++) {
        if ((a.regs >> r) & 1) {
            const VertexElement& e = a.elements[size_t(r)];
            k.elements[r] = e.format | uint32_t(e.buffer) << 8 | uint32_t(e.offset) << 16;
        }
    }
    k.topo = uint32_t(a.topology);
    k.has_rt = bound_rt_ != nullptr;
    k.has_ds = bound_ds_ != nullptr;
    k.rtfmt = bound_rt_ ? bound_rt_->fmt : 0;
    k.samples = bound_rt_ ? bound_rt_->samples : bound_ds_->samples;
    k.mv = motion_draw_;
    KeyBlend(s, k);
    if (k.has_ds) KeyDepthStencil(s, a, k);
    KeyRasterizer(s, a, k);
}

// alpha test off: compare always, in Cmp() minus 1 terms like the enabled test
constexpr float kAlphaTestAlways = float(D3D12_COMPARISON_FUNC_ALWAYS - 1);

// D3DRS_FOGTABLEMODE values
constexpr uint32_t kFogTableNone = 0;
constexpr float kFogTableLinear = 3.0f;

// table mode none under a vertex program: oFog is the blend factor, passed on as linear fog from 1 to 0
void FillFogConstants(const State& s, bool vertex_program, DrawConstants& c) {
    if (!s.rs[kRsFogEnable]) return;
    if (vertex_program && s.rs[kRsFogTableMode] == kFogTableNone) {
        c.fog[0] = 1.0f;
        c.fog[1] = 0.0f;
        c.fog[2] = 0.0f;
        c.fog[3] = kFogTableLinear;
        return;
    }
    c.fog[0] = Bits(s.rs[kRsFogStart]);
    c.fog[1] = Bits(s.rs[kRsFogEnd]);
    c.fog[2] = Bits(s.rs[kRsFogDensity]);
    c.fog[3] = float(s.rs[kRsFogTableMode]);
}

void FillSurfaceConstants(const State& s, GuestExtent size, DrawConstants& c) {
    c.surf[0] = float(size.w);
    c.surf[1] = float(size.h);
    c.surf[2] = 1.0f / s.zscale;
    Color(s.rs[kRsFogColor], c.fog_color);
    c.misc[0] = float(SimpleState(s, kMAlphaRef) & 0xFF);
    c.misc[1] = SimpleState(s, kMAlphaTestEnable) ? float(Cmp(SimpleState(s, kMAlphaFunc)) - 1) : kAlphaTestAlways;
    c.misc[2] = float(Cmp(s.rs[kRsShadowFunc]) - 1);
    c.misc[3] = s.rs[kRsSpecularEnable] ? 1.0f : 0.0f;
}

void FillCombinerConstants(const State& s, DrawConstants& c) {
    for (int i = 0; i < 8; i++) {
        Color(SimpleState(s, kMPsConstant0 + i * 4), c.pc[i * 2]);
        Color(SimpleState(s, kMPsConstant1 + i * 4), c.pc[i * 2 + 1]);
    }
    Color(SimpleState(s, kMPsFinalConstant0), c.pc[16]);
    Color(SimpleState(s, kMPsFinalConstant1), c.pc[17]);
    Color(s.rs[kRsTextureFactor], c.tfactor);
}

void D3D12Backend::FillTexelConstants(int i, const TextureDesc& d, const DrawTextures& stages, DrawConstants& c) {
    c.texsize[i][0] = float(d.width);
    c.texsize[i][1] = float(d.height);
    if (!stages.rt[i]) return;
    float k = stages.k[i];
    // a 3 console texel box per tap keeps the console chain's glow width and brightness
    if (stages.wide[i] > 0) {
        float n = WideTaps(stages.wide[i]);
        c.spread[i][0] = kGlowBoxTexels / (n * float(d.width) * k);
        c.spread[i][1] = kGlowBoxTexels / (n * float(d.height) * k);
        c.spread[i][2] = n;
    }
}

void D3D12Backend::FillTextureConstants(const State& s, const DrawTextures& stages,
                                        DrawConstants& c) {
    for (int i = 0; i < 4; i++) {
        TextureDesc d;
        if (s.textures[size_t(i)] && Describe(s.textures[size_t(i)], d)) FillTexelConstants(i, d, stages, c);
        const auto& t = s.tss[size_t(i)];
        c.bump[i][0] = Bits(t[kTssBumpEnvMat00]);
        c.bump[i][1] = Bits(t[kTssBumpEnvMat01]);
        c.bump[i][2] = Bits(t[kTssBumpEnvMat10]);
        c.bump[i][3] = Bits(t[kTssBumpEnvMat11]);
        c.bumpl[i][0] = Bits(t[kTssBumpEnvLScale]);
        c.bumpl[i][1] = Bits(t[kTssBumpEnvLOffset]);
    }
}

void MatMul(const float* x, const float* y, float* o) {
    for (int r = 0; r < 4; r++) {
        for (int col = 0; col < 4; col++) {
            o[r * 4 + col] = x[r * 4] * y[col] + x[r * 4 + 1] * y[4 + col] + x[r * 4 + 2] * y[8 + col] +
                             x[r * 4 + 3] * y[12 + col];
        }
    }
}

// HLSL mul(row vector, matrix) with column major packing wants the transpose
void Transpose(const float* m, float* o) {
    for (int r = 0; r < 4; r++) {
        for (int col = 0; col < 4; col++) o[col * 4 + r] = m[r * 4 + col];
    }
}

void InverseTranspose3x3(const float* wv, float* n) {
    float det = wv[0] * (wv[5] * wv[10] - wv[6] * wv[9]) - wv[1] * (wv[4] * wv[10] - wv[6] * wv[8]) +
                wv[2] * (wv[4] * wv[9] - wv[5] * wv[8]);
    float id = det != 0 ? 1.0f / det : 0.0f;
    for (int r = 0; r < 3; r++) {
        for (int col = 0; col < 3; col++) {
            int r1 = (r + 1) % 3;
            int r2 = (r + 2) % 3;
            int c1 = (col + 1) % 3;
            int c2 = (col + 2) % 3;
            n[r * 4 + col] = (wv[r1 * 4 + c1] * wv[r2 * 4 + c2] - wv[r1 * 4 + c2] * wv[r2 * 4 + c1]) * id;
        }
    }
}

// D3DTRANSFORMSTATETYPE indices into s.transforms
constexpr size_t kTsView = 2;
constexpr size_t kTsProjection = 3;
constexpr size_t kTsTexture0 = 16;
constexpr size_t kTsWorld = 256;

void FillTransformConstants(const State& s, GuestExtent size, DrawConstants& c) {
    uint32_t gw = size.w;
    uint32_t gh = size.h;
    // world, view, projection, then the viewport inside the target
    float wv[16];
    float wvp[16];
    MatMul(s.transforms[kTsWorld].data(), s.transforms[kTsView].data(), wv);
    MatMul(wv, s.transforms[kTsProjection].data(), wvp);
    const auto& v = s.viewport;
    float sx = float(v.w) / gw;
    float sy = float(v.h) / gh;
    float ox = (2.0f * v.x + v.w) / gw - 1;
    float oy = 1 - (2.0f * v.y + v.h) / gh;
    float vpm[16] = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, v.max_z - v.min_z, 0, ox, oy, v.min_z, 1};
    float full[16];
    MatMul(wvp, vpm, full);
    Transpose(full, c.wvp);
    Transpose(wv, c.wv);
    // normals take the inverse transpose of the upper 3x3
    float n[16] = {};
    InverseTranspose3x3(wv, n);
    Transpose(n, c.wvn);
    for (int t = 0; t < 4; t++) Transpose(s.transforms[kTsTexture0 + size_t(t)].data(), c.tm[t]);
}

// D3DLIGHT8 as floats: Type, Diffuse[4], Specular[4], Ambient[4], Position[3], Direction[3], Range, Falloff,
// Attenuation0 to 2, Theta, Phi
constexpr int kLightFloats = 26;
constexpr int kLightDiffuse = 1;
constexpr int kLightSpecular = 5;
constexpr int kLightAmbient = 9;
constexpr int kLightPosition = 13;
constexpr int kLightDirection = 16;
constexpr int kLightRange = 19;
constexpr int kLightFalloff = 20;
constexpr int kLightAttenuation0 = 21;
constexpr int kLightAttenuation1 = 22;
constexpr int kLightAttenuation2 = 23;
constexpr int kLightTheta = 24;
constexpr int kLightPhi = 25;

void LightToView(const std::array<uint32_t, kLightFloats>& l, const float* vm, float (&o)[7][4]) {
    float f[kLightFloats];
    std::memcpy(f, l.data(), sizeof(f));
    for (int j = 0; j < 4; j++) {
        o[0][j] = f[kLightDiffuse + j];
        o[1][j] = f[kLightSpecular + j];
        o[2][j] = f[kLightAmbient + j];
    }
    const float* pos = f + kLightPosition;
    const float* dir = f + kLightDirection;
    for (int j = 0; j < 3; j++) {
        o[3][j] = pos[0] * vm[j] + pos[1] * vm[4 + j] + pos[2] * vm[8 + j] + vm[12 + j];
        o[4][j] = dir[0] * vm[j] + dir[1] * vm[4 + j] + dir[2] * vm[8 + j];
    }
    o[3][3] = f[kLightRange];
    o[4][3] = f[kLightFalloff];
    o[5][0] = f[kLightAttenuation0];
    o[5][1] = f[kLightAttenuation1];
    o[5][2] = f[kLightAttenuation2];
    o[6][0] = std::cos(f[kLightTheta] * 0.5f);
    o[6][1] = std::cos(f[kLightPhi] * 0.5f);
}

void FillLightConstants(const State& s, const FixedKey& fk, DrawConstants& c) {
    std::memcpy(c.mat, s.material.data(), sizeof(float) * 16);
    c.mat[4][0] = s.material[16];
    Color(s.rs[kRsAmbient], c.amb);
    // lights to view space
    const float* vm = s.transforms[kTsView].data();
    for (int i = 0; i < 8; i++) {
        if (!((fk.types >> (i * 2)) & 3)) continue;
        LightToView(s.lights[size_t(i)], vm, c.lt[i]);
    }
}

// what the console's library adds to every viewport, in console pixels
constexpr float kXdkOffset = 0.53125f;

void D3D12Backend::UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k, const DrawTextures& stages,
                                   GuestExtent size, bool from_edge, DrawConstants& c) {
    Alloc vc = Upload(sizeof(s.vsc), 256);
    std::memcpy(vc.cpu, s.vsc.data(), sizeof(s.vsc));
    if (from_edge) {
        const float offset[2] = {s.vsc[59][0] + kXdkOffset, s.vsc[59][1] + kXdkOffset};
        std::memcpy(vc.cpu + 59 * sizeof(s.vsc[0]), offset, sizeof(offset));
    }
    Alloc dc = Upload(sizeof(DrawConstants), 256);
    FillSurfaceConstants(s, size, c);
    // The XDK half-pixel offset is in guest pixels. Each screen-space derivative
    // spans one host pixel, with independent horizontal and vertical steps.
    const Target& target = bound_rt_ ? *bound_rt_ : *bound_ds_;
    c.raster[0] = target.ScaleX();
    c.raster[1] = target.ScaleY();
    if (!from_edge && (!sh.prog || ReadsViewportOffset(s.vs->program))) {
        c.raster[2] = -0.5f * c.raster[0];
        c.raster[3] = -0.5f * c.raster[1];
    }
    if (k.topo == uint32_t(Topology::Points)) c.surf[3] = 1;
    FillFogConstants(s, sh.prog, c);
    FillCombinerConstants(s, c);
    if (ext_) ext_->Constants(reinterpret_cast<float(*)[4]>(vc.cpu), c.ext, bound_rt_, k.blend ? k.src : 1);
    FillTextureConstants(s, stages, c);
    if (sh.fixed_transform) {
        FillTransformConstants(s, size, c);
        FillLightConstants(s, sh.fk, c);
    }
    D3D12_GPU_VIRTUAL_ADDRESS prev = vc.gpu;
    if (motion_draw_ && bound_rt_) {
        // jitter in clip units of the back buffer, reactive where the colour blends
        c.jit[0] = 2.0f * jit_x_ / float(bound_rt_->w);
        c.jit[1] = -2.0f * jit_y_ / float(bound_rt_->h);
        c.jit[2] = 1;
        c.jit[3] = k.blend ? 1.0f : 0.0f;
        Alloc pc = Upload(sizeof(PrevVsConstants), 256);
        auto* p = reinterpret_cast<PrevVsConstants*>(pc.cpu);
        std::memcpy(p->cp, s.prev ? s.prev->vsc.data() : s.vsc.data(), sizeof(p->cp));
        if (sh.fixed_transform) {
            if (s.prev) {
                State old = s;  // only the matrices: world, view, projection a frame before
                old.transforms[kTsView] = s.prev->tf[0];
                old.transforms[kTsProjection] = s.prev->tf[1];
                old.transforms[kTsWorld] = s.prev->tf[6];
                DrawConstants oc{};
                FillTransformConstants(old, size, oc);
                std::memcpy(p->pwvp, oc.wvp, sizeof(p->pwvp));
            } else {
                std::memcpy(p->pwvp, c.wvp, sizeof(p->pwvp));
            }
        }
        prev = pc.gpu;
    }
    std::memcpy(dc.cpu, &c, sizeof(c));
    cl_->SetGraphicsRootConstantBufferView(0, vc.gpu);
    cl_->SetGraphicsRootConstantBufferView(1, dc.gpu);
    cl_->SetGraphicsRootConstantBufferView(4, prev);
}

void D3D12Backend::CaptureTextures(const State& s, const DrawTextures& stages) {
    for (int i = 0; i < 4; i++) {
        ID3D12Resource* res = stages.res[i];
        TextureDesc d;
        if (!s.textures[size_t(i)] || !Describe(s.textures[size_t(i)], d)) continue;
        bool tg = targets_.count(SizedTargetKey(d.data, Format(d.format).depth, d.width, d.height));
        fprintf(cap_, " | t%d %08X fmt %X %ux%u%s%s", i, d.data, d.format, d.width, d.height, tg ? " target" : "",
                res ? "" : " unbound");
        if (res && !tg && stages.info[i].kind == kTex2D && cap_seen_.insert(d.data).second) {
            cap_tex_.push_back({res, stages.sv[i].Format, d.data, d.width, d.height});
        }
    }
}

// s.vsc holds the 192 vertex shader constants in hardware order: D3D register + 96
constexpr int kVsConstants = 192;
constexpr int kVsConstantBias = 96;

void D3D12Backend::CaptureInputs(const State& s, const Assembled& a, const DrawConstants& c) {
    fprintf(cap_, "\n     verts");
    uint32_t n = 0;
    for (int r = 0; r < 16; r++) n += (a.regs >> r) & 1;
    for (size_t v = 0; v < std::min<size_t>(4, n ? a.vertices.size() / (n * 4) : 0); v++) {
        fprintf(cap_, " [");
        for (uint32_t k = 0; k < n * 4; k++) fprintf(cap_, " %g", a.vertices[v * n * 4 + k]);
        fprintf(cap_, " ]");
    }
    for (int r = 0; r < kVsConstants; r++) {
        const auto& v = s.vsc[r];
        if (v[0] || v[1] || v[2] || v[3]) {
            fprintf(cap_, "\n     c%d %g %g %g %g", r - kVsConstantBias, v[0], v[1], v[2], v[3]);
        }
    }
    fprintf(cap_, "\n     pc");
    for (size_t r = 0; r < std::size(c.pc); r++) {
        fprintf(cap_, " (%.3f %.3f %.3f %.3f)", c.pc[r][0], c.pc[r][1], c.pc[r][2], c.pc[r][3]);
    }
}

// the draw's line: its state, then its textures
void D3D12Backend::CaptureDraw(const State& s, uint32_t prim, uint32_t count, const PsoKey& k, const DrawConstants& c,
                               const DrawTextures& stages) {
    fprintf(cap_,
            "%04u draw rt %08X ds %08X prim %u count %u vs %08X ps %08X blend %u %X %X zen %u %X zwrite %u "
            "zbias %d %.2f cull %u cw %X c0 %.3f %.3f %.3f %.3f",
            cap_i_++, s.rt.data, bound_ds_ ? s.zs.data : 0, prim, count, s.vs_handle, s.ps ? s.ps->handle : 0, k.blend,
            k.src, k.dst, k.zen, k.zfunc, k.zwrite, k.zbias, k.zslope, k.cull, k.wmask, c.pc[0][0], c.pc[0][1],
            c.pc[0][2], c.pc[0][3]);
    CaptureTextures(s, stages);
}

// small draws: their inputs and constants; then ends the draw's line
void D3D12Backend::EndDrawCapture(const State& s, const Assembled& a, uint32_t count, const DrawConstants& c) {
    if (count <= kQuadVertices) CaptureInputs(s, a, c);
    fputc('\n', cap_);
}

// each shader once, as translated
void D3D12Backend::CaptureShader(const char* kind, uint64_t key, const std::string& src) {
    if (!cap_sh_.insert(key).second) return;
    char name[48];
    snprintf(name, sizeof(name), "%s_%016llX.hlsl", kind, (unsigned long long)key);
    if (FILE* f = _wfopen((cap_dir_ / name).c_str(), L"w")) {
        fwrite(src.data(), 1, src.size(), f);
        fclose(f);
    }
    fprintf(cap_, "     %s\n", name);
}

void D3D12Backend::CaptureShaders(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk) {
    CaptureShader("vs", sh.vkey, VertexHlsl(s, a, sh));
    CaptureShader("ps", sh.pkey, PixelHlsl(pk));
}

D3D12_SRV_DIMENSION NullViewDimension(uint8_t kind) {
    if (kind == kTexCube) return D3D12_SRV_DIMENSION_TEXTURECUBE;
    if (kind == kTex3D) return D3D12_SRV_DIMENSION_TEXTURE3D;
    return D3D12_SRV_DIMENSION_TEXTURE2D;
}

// A small draw whose every float2 input lies in 0..1: sprites, HUD pieces, text, full screen passes. The console's
// pixel centres sample such a quad from its first texel to half a texel short of its far edge; upscaled, the far
// edge's last half texel is drawn too, and wrapped it blends in the opposite edge (thin dark lines on HUD sprites).
// Clamped, it takes the edge texel instead, which a wrapped texture used once over 0..1 has there anyway.
bool UnitTexcoords(const Assembled& a) {
    constexpr float kLo = -1e-4f;
    constexpr float kHi = 1.0001f;
    constexpr uint32_t kSmallDrawVertices = 4096;  // most vertices a small draw has
    if (!a.vertices.empty() || !a.vertex_count || a.vertex_count > kSmallDrawVertices) return false;
    bool any = false;
    for (int r = 0; r < 16; r++) {
        const VertexElement& e = a.elements[size_t(r)];
        if (!(a.regs >> r & 1) || e.format != DXGI_FORMAT_R32G32_FLOAT) continue;
        const VertexBuffer& vb = a.buffers[e.buffer];
        if (!vb.src || !vb.stride || uint64_t(a.vertex_count) * vb.stride > vb.bytes) return false;
        for (uint32_t v = 0; v < a.vertex_count; v++) {
            float uv[2];
            std::memcpy(uv, vb.src + size_t(v) * vb.stride + e.offset, sizeof(uv));
            if (!(uv[0] >= kLo && uv[0] <= kHi && uv[1] >= kLo && uv[1] <= kHi)) return false;
        }
        any = true;
    }
    return any;
}

// The first slot of the stages' four views, made only when this frame has not made the same set yet. A resource let go
// within the frame waits in its garbage, so no other one takes its address while the set is kept.
uint32_t D3D12Backend::EnsureViewSet(const DrawTextures& stages) {
    ViewSet set;
    std::memcpy(set.res, stages.res, sizeof(set.res));
    std::memcpy(set.sv, stages.sv, sizeof(set.sv));
    if (auto it = view_sets_.find(set); it != view_sets_.end()) return it->second;
    uint32_t slot = AllocViewTable(4);
    for (int i = 0; i < 4; i++)
        dev_->CreateShaderResourceView(set.res[i], &set.sv[i], Cpu(srv_heap_.Get(), slot + i, srv_inc_));
    view_sets_.emplace(set, slot);
    return slot;
}

// a stage without a texture gets a null view of its kind; the samplers read the views after
void D3D12Backend::SetTextureViewsAndSamplers(const State& s, DrawTextures& stages, bool clamp) {
    for (int i = 0; i < 4; i++) {
        if (stages.res[i]) continue;
        stages.sv[i].ViewDimension = NullViewDimension(stages.info[i].kind);
        stages.sv[i].Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    cl_->SetGraphicsRootDescriptorTable(2, Gpu(srv_heap_.Get(), EnsureViewSet(stages), srv_inc_));
    uint32_t samplers = EnsureStageSamplers(s, stages, clamp);
    cl_->SetGraphicsRootDescriptorTable(3, Gpu(smp_heap_.Get(), samplers, smp_inc_));
}

// viewport covers the target, the guest viewport is in the shader; scissor clips to it
void D3D12Backend::SetViewportScissor(const State& s, GuestExtent size) {
    float W = float(bound_rt_ ? bound_rt_->w : bound_ds_->w);
    float H = float(bound_rt_ ? bound_rt_->h : bound_ds_->h);
    D3D12_VIEWPORT vp{0, 0, W, H, 0, 1};
    cl_->RSSetViewports(1, &vp);
    const float sx = W / size.w, sy = H / size.h;
    LONG x0 = LONG(s.viewport.x * sx);
    LONG y0 = LONG(s.viewport.y * sy);
    LONG x1 = LONG((s.viewport.x + s.viewport.w) * sx);
    LONG y1 = LONG((s.viewport.y + s.viewport.h) * sy);
    if (s.scissor_count) {
        x0 = std::max(x0, LONG(s.scissors[0] * sx));
        y0 = std::max(y0, LONG(s.scissors[1] * sy));
        x1 = std::min(x1, LONG(s.scissors[2] * sx));
        y1 = std::min(y1, LONG(s.scissors[3] * sy));
    }
    D3D12_RECT rect{std::clamp<LONG>(x0, 0, LONG(W)), std::clamp<LONG>(y0, 0, LONG(H)),
                    std::clamp<LONG>(x1, 0, LONG(W)), std::clamp<LONG>(y1, 0, LONG(H))};
    cl_->RSSetScissorRects(1, &rect);
}

void D3D12Backend::SetBlendFactorStencilRef(const State& s) {
    float bf[4];
    Color(SimpleState(s, kMBlendColor), bf);
    cl_->OMSetBlendFactor(bf);
    cl_->OMSetStencilRef(SimpleState(s, kMStencilRef) & 0xFF);
}

D3D_PRIMITIVE_TOPOLOGY PrimitiveTopology(const Assembled& a) {
    if (a.topology == Topology::Points) return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    if (a.topology == Topology::Lines) {
        return a.strip ? D3D_PRIMITIVE_TOPOLOGY_LINESTRIP : D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    }
    return a.strip ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
}

void D3D12Backend::UploadVertexBuffers(const Assembled& a) {
    D3D12_VERTEX_BUFFER_VIEW vbv[16];
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        const VertexBuffer& b = a.buffers[i];
        Alloc vb = Upload(b.bytes, 16);
        std::memcpy(vb.cpu, b.src, b.bytes);
        vbv[i] = {vb.gpu, b.bytes, b.stride};
    }
    cl_->IASetVertexBuffers(0, a.buffer_count, vbv);
    if (!replay_ && geo_cur_ < geo_log_.size()) {
        GeoRec& rec = geo_log_[geo_cur_];
        std::memcpy(rec.vbv, vbv, sizeof(D3D12_VERTEX_BUFFER_VIEW) * a.buffer_count);
        rec.vb_count = a.buffer_count;
        rec.ibv = {};
        rec.valid = true;
    }
}

void D3D12Backend::MarkerMotion(const State& s, const Assembled& a) {
    if (geo_cur_ >= geo_log_.size()) return;
    if (!replay_) {
        bool marker=false;
        for (auto tex:s.textures) {
            TextureDesc t;
            if (!tex || !Describe(tex,t) || t.width!=512 || t.height!=256 || t.format!=0x0b) continue;
            if (t.data < mem::kContiguousBase || t.data > mem::kContiguousBase+mem::kPhysicalSize-131072) continue;
            if (kernel::R32(t.data+3072)==0xd2c9c9b6 && kernel::R32(t.data+8192)==0x4f002c00) {marker=true;break;}
        }
        if (!marker) return;
        auto el=a.elements[0];
        if (marker_seen_++==0 && diag::Perf()) LOGI("circle layout: buffers=%u format=%u vertices=%u shader=%x",a.buffer_count,unsigned(el.format),a.vertex_count,s.vs_handle);
        if (a.buffer_count!=1 || el.buffer!=0 || (el.format!=DXGI_FORMAT_R32G32B32_FLOAT && el.format!=DXGI_FORMAT_R32G32B32A32_FLOAT)) return;
        auto& v=a.buffers[0];
        if (!v.src || !v.bytes || v.bytes>16384 || v.stride<unsigned(el.offset)+12 || v.bytes%v.stride) return;
        markers_[geo_cur_]=Marker{{v.src,v.src+v.bytes},v.stride,el.offset,a.pretransformed};
        return;
    }
    if (a.buffer_count!=1) return;
    auto now=markers_.find(geo_cur_);
    if (now==markers_.end()) return;
    auto& x=now->second;
    auto& rec=geo_log_[geo_cur_];
    if (!rec.valid || rec.vb_count!=1 || rec.vbv[0].SizeInBytes!=x.bytes.size() ||
        x.bytes.size()%(4*x.stride) || x.bytes.size()/x.stride>64) return;
    auto mid=x.bytes;
    auto xyz=[](const Marker& m,size_t i,int j) {
        float p; std::memcpy(&p,m.bytes.data()+i*m.stride+m.offset+4*j,4); return p;
    };
    bool moved=false;
    for (size_t i=0;i<x.bytes.size()/x.stride;i+=4) {
        float span=0;
        for(int j=0;j<(x.screen?2:3);++j)
            for(int l=1;l<4;++l) span=std::max(span,std::fabs(xyz(x,i+l,j)-xyz(x,i,j)));
        if (!std::isfinite(span) || span<0.00001f) continue;
        Marker* best=nullptr; size_t pick=0; float score=1e30f;
        for (auto& pair: prior_markers_) {
            auto& y=pair.second;
            if (x.stride!=y.stride || x.offset!=y.offset || x.screen!=y.screen ||
                y.bytes.size()%(4*y.stride) || y.bytes.size()/y.stride>64) continue;
            for (size_t k=0;k<y.bytes.size()/y.stride;k+=4) {
                if (y.used&(1u<<(k/4))) continue;
                float cost=0; bool valid=true;
                for (int j=0;j<(x.screen?2:3);j++) {
                    float base=xyz(y,k,j)-xyz(x,i,j);
                    for (int l=0;l<4;l++) {
                        float delta=xyz(y,k+l,j)-xyz(x,i+l,j);
                        if (!std::isfinite(delta) || std::fabs(delta)>(.55f*span) ||
                            std::fabs(delta-base)>(.25f*span)) valid=false;
                        cost+=delta*delta+4*(delta-base)*(delta-base);
                    }
                }
                if (valid && cost<score) {best=&y;pick=k;score=cost;}
            }
        }
        if (!best) continue;
        best->used|=1u<<(pick/4);
        if (score<1e-10f) continue;
        for (int j=0;j<(x.screen?2:3);j++) for (int l=0;l<4;l++) {
            float p=xyz(x,i+l,j)*replay_weight_+xyz(*best,pick+l,j)*(1-replay_weight_);
            std::memcpy(mid.data()+(i+l)*x.stride+x.offset+4*j,&p,4);
        }
        moved=true;
    }
    if (!moved) return;
    Alloc vb=Upload(uint32_t(mid.size()),16);
    std::memcpy(vb.cpu,mid.data(),mid.size());
    rec.vbv[0].BufferLocation=vb.gpu;
    marker_blended_++;
}

void D3D12Backend::GeoRec::Keep(const Assembled& a, uint32_t of_prim, uint32_t of_count, bool of_unit, bool of_edge) {
    prim = of_prim;
    count = of_count;
    unit = of_unit;
    from_edge = of_edge;
    regs = a.regs;
    vertex_count = a.vertex_count;
    topology = a.topology;
    strip = a.strip;
    pretransformed = a.pretransformed;
    decode = a.decode;
    elements = a.elements;
    index16 = a.index16;
    index_count = a.index_count;
    draw_count = a.draw_count;
    base_vertex = a.base_vertex;
    shaped = true;
}

// a's data stays empty: the uploaded buffers stand for it
void D3D12Backend::GeoRec::Restore(Assembled& a) const {
    a.vertices.clear();
    a.indices.clear();
    a.buffers = {};
    a.index_src = nullptr;
    a.regs = regs;
    a.vertex_count = vertex_count;
    a.topology = topology;
    a.strip = strip;
    a.pretransformed = pretransformed;
    a.decode = decode;
    a.elements = elements;
    a.buffer_count = vb_count;
    a.index16 = index16;
    a.index_count = index_count;
    a.draw_count = draw_count;
    a.base_vertex = base_vertex;
}

void D3D12Backend::DrawGeometry(const Assembled& a) {
    GeoRec* rec = CurrentGeo();
    // a replayed draw takes the geometry its first run uploaded: guest memory may hold the next frame's by now
    bool reuse = replay_ && rec && rec->valid && rec->vb_count == a.buffer_count;
    if (reuse) {
        cl_->IASetVertexBuffers(0, rec->vb_count, rec->vbv);
    } else {
        UploadVertexBuffers(a);
    }
    cl_->IASetPrimitiveTopology(PrimitiveTopology(a));
    if (a.index_count) {
        uint32_t ibytes = a.index_count * (a.index16 ? 2 : 4);
        D3D12_INDEX_BUFFER_VIEW ibv;
        if (reuse && rec->ibv.SizeInBytes == ibytes) {
            ibv = rec->ibv;
        } else {
            Alloc ib = Upload(ibytes, 4);
            std::memcpy(ib.cpu, a.index_src, ibytes);
            ibv = {ib.gpu, ibytes, a.index16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
        }
        if (rec && !replay_) {
            rec->ibv = ibv;
            rec->valid = true;
        }
        cl_->IASetIndexBuffer(&ibv);
        cl_->DrawIndexedInstanced(a.index_count, 1, 0, a.base_vertex, 0);
    } else {
        cl_->DrawInstanced(a.draw_count, 1, 0, 0);
    }
}

// calls the extension's EndDraw on every return from Draw once made
struct DrawEnd {
    Extension* e;
    ~DrawEnd() {
        if (e) e->EndDraw();
    }
};

// Assemble, timed and counted
bool D3D12Backend::AssembleDraw(const State& s, uint32_t prim, uint32_t start, uint32_t count,
                                const uint8_t* indices, Assembled& a) {
    auto perf_t = PerfClock::now();
    bool assembled = Assemble(s, prim, start, count, indices, a);
    g_perf.assemble += PerfMs(perf_t);
    g_perf.verts += a.vertex_count;
    g_perf.raw += a.vertices.empty();
    return assembled;
}

bool D3D12Backend::EnsureQueries() {
    if (query_counts_) return true;
    D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_OCCLUSION, kQueries, 0};
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd = BufferDesc(uint64_t(kQueries) * sizeof(uint64_t));
    void* p = nullptr;
    bool made = SUCCEEDED(dev_->CreateQueryHeap(&qd, IID_PPV_ARGS(&query_heap_))) &&
                SUCCEEDED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                        nullptr, IID_PPV_ARGS(&query_rb_))) &&
                SUCCEEDED(query_rb_->Map(0, nullptr, &p));
    if (!made) {
        LOG_FIRST(1, "d3d12: no occlusion queries, visibility tests stay pending");
        return false;
    }
    query_counts_ = static_cast<const uint64_t*>(p);
    return true;
}

// a draw while the title counts visible pixels gets an occlusion query of its own, kNoQuery otherwise
uint32_t D3D12Backend::BeginCountedDraw(const State& s) {
    if (!s.simple[kMCountEnable >> 2] || !EnsureQueries()) return kNoQuery;
    uint32_t query = query_next_++ % kQueries;
    cl_->BeginQuery(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, query);
    return query;
}

void D3D12Backend::EndCountedDraw(uint32_t query) {
    if (query == kNoQuery) return;
    cl_->EndQuery(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, query);
    uint64_t at = uint64_t(query) * sizeof(uint64_t);
    cl_->ResolveQueryData(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, query, 1, query_rb_.Get(), at);
    counted_.push_back({query, SamplesPerPixel()});
}

// the console counts its own pixels: the bound target's scale and multisampling come out
float D3D12Backend::SamplesPerPixel() const {
    const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    if (!t || !t->gw || !t->gh) return 1;
    float area = float(t->w) * float(t->h) / (float(t->gw) * float(t->gh));
    return area * float(t->samples);
}

// reports whose draws the GPU has finished, written as the console's GPU writes them: time, count, then 0 for done
void D3D12Backend::DeliverReports() {
    constexpr uint32_t kTime = 0;
    constexpr uint32_t kTimeHigh = 4;
    constexpr uint32_t kCount = 8;
    constexpr uint32_t kStatus = 12;
    uint64_t done = fence_->GetCompletedValue();
    while (!reports_.empty() && reports_.front().fence <= done) {
        const Report& r = reports_.front();
        double pixels = 0;
        for (const Query& q : r.queries) pixels += double(query_counts_[q.index]) / q.samples_per_pixel;
        {
            std::lock_guard lock(finished_m_);
            finished_[r.va] = {uint32_t(std::lround(pixels)), presents_};
        }
        kernel::W32(r.va + kTime, uint32_t(presents_));
        kernel::W32(r.va + kTimeHigh, 0);
        kernel::W32(r.va + kCount, uint32_t(std::lround(pixels)));
        std::atomic_thread_fence(std::memory_order_release);
        kernel::W32(r.va + kStatus, 0);
        reports_.pop_front();
    }
}

// A result up to a few frames old says as much about a glow. After a longer pause it is about something else, and
// nothing seen yet is what a test starts from.
uint32_t D3D12Backend::LastReport(uint32_t report) {
    constexpr uint64_t kRecentPresents = 8;
    std::lock_guard lock(finished_m_);
    auto it = finished_.find(report);
    return it != finished_.end() && it->second.present + kRecentPresents >= presents_seen_.load() ? it->second.pixels : 0;
}

// London's court blends with a backdrop that ends inside the camera frustum
// near the lower left sideline. Extend that strip along Z, keeping its opposite
// edge (Z ~= 1572) in place. Only change the upload, never guest memory.
static bool LondonBackdrop(const State& s, const Assembled& a, uint32_t prim, uint32_t count) {
    if (prim != 6 || count != 22 || a.index_count != 22 || a.vertex_count != 16 ||
        a.buffer_count != 3 || a.elements[0].buffer != 0 || a.elements[0].offset != 0 ||
        a.elements[0].format != DXGI_FORMAT_R32G32B32_FLOAT ||
        a.buffers[0].stride != 12 || a.buffers[0].bytes != 192 || !s.textures[0]) return false;
    TextureDesc t;
    if (!Describe(s.textures[0], t) || t.width != 128 || t.height != 128 || t.format != 0x0C) return false;
    constexpr uint32_t bytes = 128 * 128 / 2;  // DXT1 base level
    if (t.data < mem::kContiguousBase || t.data > mem::kContiguousBase + mem::kPhysicalSize - bytes) return false;
    return Hash(kernel::HostPtr(t.data), bytes) == 0xCC57ADFB0849A22Aull;
}

// The title's screen effects start at -0.53125 and count on kXdkOffset, which no other draw here needs. Without it they end
// that far from the right and bottom edge, and the picture is darker there.
static bool FromEdge(const Assembled& a) {
    if (!a.vertices.empty() || !a.vertex_count || a.vertex_count > 4 || !(a.regs & 1)) return false;
    const VertexElement& e = a.elements[0];
    if (e.format != DXGI_FORMAT_R32G32_FLOAT && e.format != DXGI_FORMAT_R32G32B32_FLOAT &&
        e.format != DXGI_FORMAT_R32G32B32A32_FLOAT) return false;
    const VertexBuffer& vb = a.buffers[e.buffer];
    float at[2];
    if (!vb.src || vb.bytes < e.offset + sizeof(at)) return false;
    std::memcpy(at, vb.src + e.offset, sizeof(at));
    return at[0] == -kXdkOffset && at[1] == -kXdkOffset;
}

void D3D12Backend::Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) {
    PerfScope perf_draw{g_perf.draw};
    g_perf.draws++;
    if (replay_) {
        geo_cur_ = replay_seq_++;
    } else {
        geo_cur_ = geo_log_.size();
        geo_log_.emplace_back();
    }
    if (cap_) CapStep(s.rt);
    if (DepthCopy(s)) return;
    DrawEnd draw_end{ext_};
    if (ext_) ext_->BeginDraw(s);
    Assembled& a = asm_;
    GeoRec* rec = CurrentGeo();
    const bool shaped = replay_ && rec && rec->valid && rec->shaped && rec->prim == prim && rec->count == count;
    if (shaped) rec->Restore(a);
    else if (!AssembleDraw(s, prim, start, count, indices, a)) return;
    // past the ring every upload is a buffer of its own: seconds lost on a frame that draws a whole level once
    if (CurrentFrame().used > kUploadSize - kUploadReserve) Submit(true);
    if (!BindTargets(s)) return;
    if (ext_ && ext_->Bound(*this, s, bound_rt_, bound_ds_, a.pretransformed) && !BindTargets(s)) return;

    // vertex shader
    DrawShaders sh = ClassifyShaders(s, a, count);
    sh.motion = motion_draw_;
    if (sh.prog) EnsureProgramHash(s);
    sh.vkey = VertexKey(s, a, sh);
    EnsureVertexShader(s, a, sh);

    // stage textures, then the pixel shader made for them
    DrawTextures stages;
    if (!BindStageTexturesAndTargets(s, stages)) return;
    PixelKey pk = MakePixelKey(s, stages.info);
    pk.quad = sh.quad;
    pk.mv = motion_draw_;
    sh.motion = motion_draw_;
    sh.pkey = Hash(&pk, sizeof(pk));
    EnsurePixelShader(pk, sh);
    if (!sh.vs_code || !sh.ps_code) return;

    // pipeline
    PsoKey k;
    BuildPipelineKey(s, a, sh.vh, sh.ph, k);
    ID3D12PipelineState* pso = EnsurePipeline(s, a, sh, pk, k);
    if (!pso) return;
    cl_->SetPipelineState(pso);

    // constants
    GuestExtent size;
    SurfaceSize(bound_rt_ ? s.rt : s.zs, size.w, size.h);
    DrawConstants c{};
    const bool from_edge = shaped ? rec->from_edge : FromEdge(a);
    UploadConstants(s, sh, k, stages, size, from_edge, c);

    if (cap_) {
        CaptureDraw(s, prim, count, k, c, stages);
        EndDrawCapture(s, a, count, c);
        CaptureShaders(s, a, sh, pk);
    }

    // texture views and samplers, viewport and scissor, blend factor and stencil reference
    const bool unit = shaped ? rec->unit : UnitTexcoords(a);
    SetTextureViewsAndSamplers(s, stages, unit);
    SetViewportScissor(s, size);
    SetBlendFactorStencilRef(s);

    // geometry, counted while the title runs a visibility test
    uint32_t query = BeginCountedDraw(s);

    if (diag::Perf() && s.vsc[3][3]==1 && s.vsc[163][3]==1 && s.vs_handle) {
        static uint64_t seq=~uint64_t(0);
        static std::unordered_set<uint32_t> seen;
        if(seq!=trace_seq_){seen.clear();seq=trace_seq_;}
        if(seen.insert(s.vs_handle).second && (s.vsc[169][0]==1 || trace_seq_%30<2)){
            LOGI("V7 draw %llu vs %x depth %u/%x stencil %u/%x ref %u c169 %.3f c168w %.3f clip %.6f %.6f %.6f %.6f",
                (unsigned long long)seq,s.vs_handle,s.rs[kRsZEnable],SimpleState(s,kMZFunc),s.rs[kRsStencilEnable],SimpleState(s,kMStencilFunc),SimpleState(s,kMStencilRef),
                s.vsc[169][0],s.vsc[168][3],s.vsc[164][3],s.vsc[165][3],s.vsc[166][3],s.vsc[167][3]);
        }
    }

    if (app::Get().interp) MarkerMotion(s,a);
    // Replay reuses the first pass's uploaded vertex buffer.
    if (!replay_ && LondonBackdrop(s, a, prim, count)) {
        float positions[16][3];
        auto& source = a.buffers[0].src;
        const auto* original = source;
        std::memcpy(positions, original, sizeof(positions));
        for (auto& p : positions) p[2] = 1.5f * p[2] - 786.f;
        source = reinterpret_cast<const uint8_t*>(positions);
        DrawGeometry(a);
        source = original;
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) LOGR("London: extended court backdrop");
    } else {
        DrawGeometry(a);
    }
    if (!replay_ && rec) rec->Keep(a, prim, count, unit, from_edge);
    EndCountedDraw(query);
}

// a guest rect scaled to the target and clamped to it
D3D12_RECT ScaledRect(const Target& t, int x0, int y0, int x1, int y1) {
    const float sx = t.ScaleX(), sy = t.ScaleY();
    return {std::clamp<LONG>(LONG(x0 * sx), 0, t.w), std::clamp<LONG>(LONG(y0 * sy), 0, t.h),
            std::clamp<LONG>(LONG(x1 * sx), 0, t.w), std::clamp<LONG>(LONG(y1 * sy), 0, t.h)};
}

// rs: the rects buffer, reused across targets
void D3D12Backend::ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<D3D12_RECT>& rs) {
    rs.clear();
    if (c.count && c.rects) {
        for (uint32_t i = 0; i < c.count; i++) {
            int32_t r[4];
            std::memcpy(r, c.rects + size_t(i) * sizeof(r), sizeof(r));
            rs.push_back(ScaledRect(t, r[0], r[1], r[2], r[3]));
        }
    } else {
        const auto& v = s.viewport;
        rs.push_back(ScaledRect(t, int(v.x), int(v.y), int(v.x + v.w), int(v.y + v.h)));
    }
    if (t.depth) {
        RasterTarget(t);
        D3D12_CLEAR_FLAGS cf = D3D12_CLEAR_FLAGS(((c.flags & kClearZ) ? D3D12_CLEAR_FLAG_DEPTH : 0) |
                                                 ((c.flags & kClearStencil) ? D3D12_CLEAR_FLAG_STENCIL : 0));
        cl_->ClearDepthStencilView(Cpu(dsv_heap_.Get(), t.view, dsv_inc_), cf, std::clamp(c.z, 0.0f, 1.0f),
                                   UINT8(c.stencil), UINT(rs.size()), rs.data());
    } else {
        // pixels the CPU wrote before this clear go in first, a later upload would paint over the clear
        if (LatchCpuWrite(t)) UploadTarget(t, s.rt);
        RasterTarget(t);
        float col[4];
        Color(c.color, col);
        for (int i = 0; t.range != 1 && i < 3; i++) col[i] /= t.range;
        cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), t.view, rtv_inc_), col, UINT(rs.size()), rs.data());
    }
    t.drawn = true;
}

void D3D12Backend::Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
                         uint32_t stencil) {
    PerfScope perf_clear{g_perf.clear};
    if (cap_) {
        CapStep(s.rt);
        fprintf(cap_, "%04u clear rt %08X ds %08X flags %X color %08X z %.3f\n", cap_i_++, s.rt.data, s.zs.data, flags,
                color, z);
    }
    Target* rt = (flags & kClearTarget) ? EnsureTarget(s.rt, false) : nullptr;
    Target* ds = (flags & (kClearZ | kClearStencil)) ? EnsureTarget(s.zs, true) : nullptr;
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(rt ? s.rt : s.zs, gw, gh);
    std::vector<D3D12_RECT> rs;
    ClearArgs c{.count = count, .rects = rects, .flags = flags, .color = color, .z = z, .stencil = stencil};
    for (Target* t : {rt, ds}) {
        if (t) ClearTarget(*t, s, c, rs);
    }
}

// CopyRects' guest lists: src_rects RECTs, dst_points POINTs, all int32
constexpr uint32_t kGuestRectBytes = 16;
constexpr uint32_t kRectLeft = 0;
constexpr uint32_t kRectTop = 4;
constexpr uint32_t kRectRight = 8;
constexpr uint32_t kRectBottom = 12;
constexpr uint32_t kGuestPointBytes = 8;
constexpr uint32_t kPointX = 0;
constexpr uint32_t kPointY = 4;

struct GuestRect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

struct GuestPoint {
    int32_t x;
    int32_t y;
};

GuestRect ReadGuestRect(uint32_t rects, uint32_t i) {
    uint32_t r = rects + i * kGuestRectBytes;
    GuestRect g;
    g.left = int32_t(kernel::R32(r + kRectLeft));
    g.top = int32_t(kernel::R32(r + kRectTop));
    g.right = int32_t(kernel::R32(r + kRectRight));
    g.bottom = int32_t(kernel::R32(r + kRectBottom));
    return g;
}

GuestPoint ReadGuestPoint(uint32_t points, uint32_t i) {
    uint32_t p = points + i * kGuestPointBytes;
    GuestPoint g;
    g.x = int32_t(kernel::R32(p + kPointX));
    g.y = int32_t(kernel::R32(p + kPointY));
    return g;
}

// a drawn copy's rect in guest pixels: the source corners and where it lands
struct DrawnRect {
    float x0 = 0;
    float y0 = 0;
    float x1 = 0;
    float y1 = 0;
    float dx = 0;
    float dy = 0;
};

// without dst_points the rect lands where it is
DrawnRect ReadDrawnRect(uint32_t src_rects, uint32_t dst_points, uint32_t i) {
    GuestRect g = ReadGuestRect(src_rects, i);
    DrawnRect r;
    r.x0 = float(g.left);
    r.y0 = float(g.top);
    r.x1 = float(g.right);
    r.y1 = float(g.bottom);
    r.dx = r.x0;
    r.dy = r.y0;
    if (dst_points) {
        GuestPoint p = ReadGuestPoint(dst_points, i);
        r.dx = float(p.x);
        r.dy = float(p.y);
    }
    return r;
}

// a guest coordinate read as unsigned, times the host scale
UINT ScaleUnsigned(int32_t v, float sc) { return UINT(uint32_t(v) * sc); }

// a drawn copy's taps round down a ratio a hair over a whole number
constexpr float kTapsSlack = 1e-3f;

// one Blit per rect: for formats that differ
void D3D12Backend::CopyByDraw(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state,
                              Target& dst_t, const CopyList& l) {
    Transition(src_res, src_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    RasterTarget(dst_t);
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Cpu(rtv_heap_.Get(), dst_t.view, rtv_inc_);
    cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    const float ratio = std::max(src_t.ScaleX() / dst_t.ScaleX(), src_t.ScaleY() / dst_t.ScaleY());
    const float sx = dst_t.ScaleX(), sy = dst_t.ScaleY();
    bool listed = l.count && l.src_rects;
    uint32_t n = listed ? l.count : 1;
    for (uint32_t i = 0; i < n; i++) {
        float whole_w = float(std::min(src_t.gw, dst_t.gw));
        float whole_h = float(std::min(src_t.gh, dst_t.gh));
        DrawnRect r{.x0 = 0, .y0 = 0, .x1 = whole_w, .y1 = whole_h};
        if (listed) r = ReadDrawnRect(l.src_rects, l.dst_points, i);
        if (r.x1 <= r.x0 || r.y1 <= r.y0) continue;
        D3D12_VIEWPORT vp{r.dx * sx, r.dy * sy, (r.x1 - r.x0) * sx, (r.y1 - r.y0) * sy,
                          0, 1};
        LONG right = std::min(LONG(vp.TopLeftX + vp.Width), LONG(dst_t.w));
        LONG bottom = std::min(LONG(vp.TopLeftY + vp.Height), LONG(dst_t.h));
        D3D12_RECT scissor{LONG(vp.TopLeftX), LONG(vp.TopLeftY), right, bottom};
        if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) continue;
        cl_->RSSetViewports(1, &vp);
        cl_->RSSetScissorRects(1, &scissor);
        float uv[4] = {r.x0 / src_t.gw, r.y0 / src_t.gh, (r.x1 - r.x0) / src_t.gw, (r.y1 - r.y0) / src_t.gh};
        uint32_t taps = uint32_t(std::ceil(std::max(ratio, 1.0f) - kTapsSlack));
        float mul = 1 / dst_t.range;
        BlitOptions o{.alpha = true, .taps = taps, .mul = mul, .rtv = dst_t.fmt, .samples = dst_t.samples};
        Blit(src_res, src_t.fmt, uv, o);
    }
    dst_t.drawn = true;
    bound_rt_ = bound_ds_ = nullptr;
}

// one CopyTextureRegion per rect, clamped to both targets
void D3D12Backend::CopyByRegion(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state,
                                Target& dst_t, const CopyList& l) {
    Transition(src_res, src_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(dst_t.res.Get(), dst_t.state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dl{dst_t.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION sl{src_res, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const float sx = dst_t.ScaleX(), sy = dst_t.ScaleY();
    bool listed = l.count && l.src_rects;
    uint32_t n = listed ? l.count : 1;
    for (uint32_t i = 0; i < n; i++) {
        D3D12_BOX b{0, 0, 0, std::min(src_t.w, dst_t.w), std::min(src_t.h, dst_t.h), 1};
        uint32_t dx = 0;
        uint32_t dy = 0;
        if (listed) {
            GuestRect r = ReadGuestRect(l.src_rects, i);
            b.left = ScaleUnsigned(r.left, sx);
            b.top = ScaleUnsigned(r.top, sy);
            b.right = std::min(ScaleUnsigned(r.right, sx), src_t.w);
            b.bottom = std::min(ScaleUnsigned(r.bottom, sy), src_t.h);
            dx = b.left;
            dy = b.top;
            if (l.dst_points) {
                GuestPoint p = ReadGuestPoint(l.dst_points, i);
                dx = ScaleUnsigned(p.x, sx);
                dy = ScaleUnsigned(p.y, sy);
            }
        }
        if (b.right <= b.left || b.bottom <= b.top || dx >= dst_t.w || dy >= dst_t.h) continue;
        b.right = std::min<UINT>(b.right, b.left + dst_t.w - dx);
        b.bottom = std::min<UINT>(b.bottom, b.top + dst_t.h - dy);
        cl_->CopyTextureRegion(&dl, dx, dy, 0, &sl, &b);
    }
    dst_t.drawn = true;
    bound_rt_ = bound_ds_ = nullptr;
}

void D3D12Backend::Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects,
                        uint32_t dst_points) {
    PerfScope perf_copy{g_perf.copy};
    Target* src_t = FindTarget(src, false);
    if (cap_) {
        const char* from = "memory";
        if (src_t) from = src_t->drawn ? "target" : "idle target";
        fprintf(cap_, "%04u copy %08X %s to %08X\n", cap_i_++, src.data, from, dst.data);
    }
    // pixels the CPU made: the copy happens in memory, textures and targets pick it up from there
    if (!src_t || !src_t->drawn) {
        if (!CopySurfaceMemory(src, dst, count, src_rects, dst_points)) {
            LOG_FIRST(8, "d3d12: CopyRects %08X to %08X skipped", src.data, dst.data);
        } else if (Target* dst_t = FindTarget(dst, false)) {
            UploadTarget(*dst_t, dst);
        }
        return;
    }
    Resolve(*src_t);
    Target* dst_t = EnsureTarget(dst, false);
    if (!dst_t || src_t == dst_t) return;
    CopyList l{.count = count, .src_rects = src_rects, .dst_points = dst_points};
    if (dst_t->ms || src_t->fmt != dst_t->fmt || src_t->ScaleX() != dst_t->ScaleX() ||
        src_t->ScaleY() != dst_t->ScaleY()) {
        // Raw copies cannot resample between the scene and an offscreen surface.
        CopyByDraw(*src_t, src_t->res.Get(), src_t->state, *dst_t, l);
        return;
    }
    CopyByRegion(*src_t, src_t->res.Get(), src_t->state, *dst_t, l);
    if (cap_) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_copy_%08X", cap_i_, dst_t->data);
        CapSave(*dst_t, name);
    }
}

void D3D12Backend::ResizeSwap() {
    HWND hwnd = static_cast<HWND>(app::Window());
    RECT rc;
    if (!GetClientRect(hwnd, &rc)) return;  // the window closed while a frame was on its way
    uint32_t w = std::max<LONG>(rc.right - rc.left, 1);
    uint32_t h = std::max<LONG>(rc.bottom - rc.top, 1);
    if (w == bb_w_ && h == bb_h_) return;
    Submit(true);  // only the present list has back buffers in it
    for (auto& b : bb_) b.Reset();
    HRESULT hr = swap_->ResizeBuffers(kFrames, w, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                                      tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    if (FAILED(hr)) CheckPresent(dev_.Get(), hr);
    if (!CreateBackBufferViews()) {
        logx::Flush();
        TellNoRenderer();
        std::_Exit(3);
    }
    if (FAILED(hr)) return;
    bb_w_ = w;
    bb_h_ = h;
}

void D3D12Backend::FinishCapture(const Surface& front) {
    CapStep(Surface{});
    if (Target* f = FindTarget(front, false)) CapSave(*f, "final");
    for (auto& t : cap_tex_) {
        char name[32];
        snprintf(name, sizeof(name), "tex_%08X", t.data);
        D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        CapSave({.res = t.res.Get(), .state = &st, .fmt = t.fmt, .w = t.w, .h = t.h}, name);
    }
    fclose(cap_);
    cap_ = nullptr;
    cap_tex_.clear();
    LOGI("d3d12: frame captured to %s", cap_dir_.string().c_str());
}

void D3D12Backend::StartCapture() {
    SYSTEMTIME tm;
    GetLocalTime(&tm);
    char stamp[32];
    snprintf(stamp, sizeof(stamp), "%02u%02u%02u", tm.wHour, tm.wMinute, tm.wSecond);
    std::error_code ec;
    cap_dir_ = std::filesystem::weakly_canonical(app::ExeDir() / diag::CaptureDir() / stamp, ec);
    std::filesystem::create_directories(cap_dir_, ec);
    cap_ = _wfopen((cap_dir_ / "frame.txt").c_str(), L"w");
    cap_i_ = cap_rt_ = 0;
    cap_seen_.clear();
    cap_sh_.clear();
}

// ramp_ holds the red, green and blue ramps, 256 entries each
constexpr int kRampRed = 0;
constexpr int kRampGreen = 256;
constexpr int kRampBlue = 512;

void D3D12Backend::UploadGammaRamp() {
    constexpr uint32_t kRampBytes = 256 * 4;  // one BGRA texel per ramp entry
    ramp_dirty_ = false;
    Alloc a = Upload(kRampBytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    bool identity = true;
    for (int i = 0; i < 256; i++) {
        uint8_t* p = a.cpu + i * 4;
        p[0] = ramp_[kRampBlue + i];
        p[1] = ramp_[kRampGreen + i];
        p[2] = ramp_[kRampRed + i];
        p[3] = 255;
        identity &= ramp_[kRampRed + i] == i && ramp_[kRampGreen + i] == i && ramp_[kRampBlue + i] == i;
    }
    gamma_ = !identity;
    Transition(lut_.Get(), lut_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dl{lut_.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION sl{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    sl.PlacedFootprint.Offset = a.off;
    sl.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, 256, 1, 1, kRampBytes};
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
}

bool D3D12Backend::BlitMovie(const float* uv) {
    // Interpolation may present twice between guest movie draws.
    if (warmedMovie_) {
        if (presents_ > 1200) {
            movieStream_.reset();
            warmedMovie_.reset();
        }
        return false;
    }
    if (presents_ - movieSeen_ > 2 || kernel::movieRequest.load() != moviePath_) {
        LOGR("Movie mod: released after frame %d, %d uploads", movieFrame_, movieUploads_);
        if (movieImage_) CurrentFrame().garbage.push_back(std::move(movieImage_));
        movieStream_.reset();
        // Reuse the gap between clips to fill the four-frame queue before
        // VP6 starts the intro clock. Keep only one decoder alive at a time.
        if (presents_ < 1200 && kernel::introMovie && kernel::startupMovie && *moviePath_ == *kernel::startupMovie) {
            warmedMovie_ = kernel::introMovie;
            movieStream_ = std::make_unique<MovieStream>(*warmedMovie_);
        }
        return false;
    }
    auto now = std::chrono::steady_clock::now();
    if (moviePlaying_) {
        double dt = std::chrono::duration<double>(now - movieTick_).count();
        movieTime_ += dt > .25 ? .016667 : dt;
    }
    movieTick_ = now;
    moviePlaying_ = true;
    int index = int(movieTime_ * 30000 / 1001);
    if (index > movieFrame_) {
        MovieStream::Frame frame{-1, {}};
        bool live = movieStream_->take(index, frame);
        if (frame.index >= 0) {
            if (frame.index != movieFrame_ + 1)
                LOGR("Movie mod: skipped frames %d to %d at %.3f s", movieFrame_ + 1, frame.index - 1, movieTime_);
            auto tex = CreatePixelTexture(frame.pixels, 1920 * 4, 1920, 1080);
            if (movieImage_) CurrentFrame().garbage.push_back(std::move(movieImage_));
            movieImage_ = std::move(tex);
            movieFrame_ = frame.index;
            movieUploads_++;
        } else if (!live && movieFrame_ < 0) {
            LOGR("Movie mod: decoder unavailable or invalid MP4, using VP6");
            movieStream_.reset();
            return false;
        }
    }
    if (!movieImage_ || index > movieFrame_ + 3) return false;
    Blit(movieImage_.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, uv, {.gamma = gamma_});
    return true;
}

#include "anti_aliasing.inc"

void D3D12Backend::BlitFrame(Target& t) {
    // 16:9 when the console reports a widescreen display, else 4:3
    bool wide = app::Widescreen();
    float aspect = wide ? 16.0f / 9.0f : 4.0f / 3.0f;
    float w = float(bb_w_);
    float h = float(bb_h_);
    float vw = std::min(w, h * aspect);
    float vh = vw / aspect;
    float uv[4] = {0, 0, 1, 1};
    D3D12_VIEWPORT vp{(w - vw) / 2, (h - vh) / 2, vw, vh, 0, 1};
    D3D12_RECT scissor{0, 0, LONG(bb_w_), LONG(bb_h_)};
    cl_->RSSetViewports(1, &vp);
    cl_->RSSetScissorRects(1, &scissor);
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (movieStream_ && BlitMovie(uv)) return;
    Blit(t.res.Get(), t.fmt, uv, {.gamma = gamma_});
}

void D3D12Backend::RenderUi() {
    std::lock_guard lock(app::UiLock());
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    app::video::Frame(up_failed_,up_key_,tearing_);
    if (app::kGame.ui) app::kGame.ui(fps_);
    ImGui::Render();
    ID3D12DescriptorHeap* uh[] = {ui_heap_.Get()};
    cl_->SetDescriptorHeaps(1, uh);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cl_.Get());
}

void D3D12Backend::DrawFrame(Target* t, uint32_t bi) {
    D3D12_RESOURCE_STATES bs = D3D12_RESOURCE_STATE_PRESENT;
    Transition(bb_[bi].Get(), bs, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Cpu(rtv_heap_.Get(), kRtvCount + bi, rtv_inc_);
    // no black under a picture that covers the whole window: it would cost a third of this step
    const float shape = app::Widescreen() ? 16.0f / 9.0f : 4.0f / 3.0f;
    const bool covered = t && !bootMasked_ && !movieStream_ && std::abs(float(bb_w_) - float(bb_h_) * shape) < 0.01f;
    float black[4] = {0, 0, 0, 1};
    if (!covered) cl_->ClearRenderTargetView(rh, black, 0, nullptr);
    cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    // Keep presenting the black clear through the alternating boot buffers.
    // Leave host UI, window visibility, game rendering and movie timing alone.
    if (bootMasked_ && (presents_ >= 90 || std::chrono::steady_clock::now() >= bootDeadline_)) {
        bootMasked_ = false;
        LOGR("Boot: no movie draw, restoring game picture");
    }
    if (t && !bootMasked_) {
        bool filtered = !movieStream_ && app::Get().upscaler == "off" && app::Get().anti_aliasing == "smaa";
        if (filtered && ApplySmaa(*t)) {
            Target output;
            output.res = blended_.res;
            output.fmt = blended_.fmt;
            output.state = blended_.state;
            cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
            BlitFrame(output);
            blended_.state = output.state;
        } else {
            if (filtered) {
                up_failed_ = true;
                cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
                LOG_FIRST(1, "AA: SMAA unavailable");
            }
            BlitFrame(*t);
        }
    }
    RenderUi();
    Transition(bb_[bi].Get(), bs, D3D12_RESOURCE_STATE_PRESENT);
}

// Synced, the newest picture handed over goes up at the next refresh, whole. Nothing waits here: app::Pacer hands over
// one for each refresh. With VRR the screen follows the pictures. With both off a picture can go up mid-refresh.
HRESULT D3D12Backend::SwapPresent() {
    const app::Settings& s = app::Get();
    app::Sync sync = app::SyncOf(s);
    if (s.interp) sync = app::Interpolated(sync, app::RefreshHz());
    HRESULT hr = swap_->Present(0, sync != app::Sync::VSync && tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
#ifdef FS2_STABILITY_TESTS
    // when each picture reached the screen, as Windows tells it
    static FILE* out = std::getenv("FS2_TEST_CADENCE") ? _wfopen((app::ExeDir() / "screen.tsv").c_str(), L"w") : nullptr;
    if (out) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        DXGI_FRAME_STATISTICS st{};
        UINT id = 0;
        swap_->GetLastPresentCount(&id);
        HRESULT got = swap_->GetFrameStatistics(&st);
        fprintf(out, "%lld\t%u\t%u\t%lld\t%lx\n", now.QuadPart, id, st.PresentCount, st.SyncQPCTime.QuadPart, (unsigned long)got);
        fflush(out);
    }
#endif
    return hr;
}

void D3D12Backend::ReleaseOldTextures() {
    constexpr uint64_t kSweepEvery = 60;    // presents between sweeps
    constexpr size_t kTexturesKept = 2048;  // no sweep below this many
    constexpr uint64_t kIdleFrames = 600;
    // textures unused for ten seconds go, levels stream theirs in and out
    if (presents_ % kSweepEvery != 0 || textures_.size() <= kTexturesKept) return;
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (it->second.frame + kIdleFrames < presents_) {
            CurrentFrame().garbage.push_back(it->second.res);
            it = textures_.erase(it);
        } else {
            ++it;
        }
    }
}

void D3D12Backend::ResetFrame() {
    Frame& f = CurrentFrame();
    if (f.fence && fence_->GetCompletedValue() < f.fence) {
        auto perf_wait = PerfClock::now();
        WaitFence(f.fence);
        g_perf.wait += PerfMs(perf_wait);
    }
    ReadStamps();
    f.alloc->Reset();
    f.garbage.clear();
    f.used = 0;
    RewindViews();
    cl_->Reset(f.alloc.Get(), nullptr);
    Begin();
    aux_id_++;
    TimeStamp(0);
    if (!geo_log_.empty()) {
        prior_markers_.swap(markers_); markers_.clear();
        if (frame_ % 120 < 2 && diag::Perf()) {
            LOGI("circle-test: %u identified, %u geometry midpoints", marker_seen_, marker_blended_);
            marker_seen_=marker_blended_=0;
        }
    }
    geo_log_.clear();
    frame_resets_ = ring_resets_;
    NextJitter();
}

void D3D12Backend::CountFps() {
    fps_n_++;
    auto now = std::chrono::steady_clock::now();
    double el = std::chrono::duration<double>(now - fps_t_).count();
    if (el >= 0.5) {
        fps_ = fps_n_ / el;
        fps_n_ = 0;
        fps_t_ = now;
    }
}

void LogPerf() {
    static PerfClock::time_point perf_start = PerfClock::now();
    static uint64_t perf_frames = 0;
    perf_frames++;
    double el = PerfMs(perf_start);
    if (el >= 1000.0) {
        Perf& p = g_perf;
        double n = double(perf_frames);
        double host = p.draw + p.clear + p.copy + p.present + p.sync;
        LOGI("perf: %.1f fps %.2f ms/frame | host %.2f (draw %.2f: assemble %.2f bind %.2f [check %.2f, upload %.2f] "
             "compile %.2f; clear %.2f copy %.2f sync %.2f present %.2f [swap %.2f wait %.2f]) other %.2f",
             n * 1000.0 / el, el / n, host / n, p.draw / n, p.assemble / n, p.bind / n, p.sig / n, p.texup / n,
             p.compile / n, p.clear / n, p.copy / n, p.sync / n, p.present / n, p.swap / n, p.wait / n,
             (el - host) / n);
        LOGI("perf: title thread per frame: recording %.2f ms, waiting %.2f ms (%.1f waits: read-back %.2f "
             "resource %.2f fence %.2f flush %.2f copy %.2f, next frame %.2f) | read-backs waited for: %.1f lock, "
             "%.1f NOOVERWRITE",
             g_perf_capture_ns.exchange(0) / n / 1e6, g_perf_wait_ns.exchange(0) / n / 1e6,
             g_perf_waits.exchange(0) / n, g_perf_wait_kind_ns[0].exchange(0) / n / 1e6,
             g_perf_wait_kind_ns[1].exchange(0) / n / 1e6, g_perf_wait_kind_ns[2].exchange(0) / n / 1e6,
             g_perf_wait_kind_ns[3].exchange(0) / n / 1e6, g_perf_wait_kind_ns[4].exchange(0) / n / 1e6,
             g_perf_wait_kind_ns[5].exchange(0) / n / 1e6, g_perf_sync_block.exchange(0) / n,
             g_perf_sync_late.exchange(0) / n);
        LOGI("perf: per frame %.0f draws (%.0f raw) %.0fk verts %.1f MB upload %.1f overflow | %.0f checks %.2f MB "
             "hashed | %.1f tex uploads %.2f MB, %.1f new tex, %.1f new targets, %.1f target uploads, %.1f shrinks, "
             "%.1f read-backs %.1f late | %llu shaders %llu psos this second",
             p.draws / n, p.raw / n, p.verts / n / 1000.0, p.upload / n / 1048576.0, p.overflow / n, p.sigs / n,
             p.sig_bytes / n / 1048576.0, p.texups / n, p.texup_bytes / n / 1048576.0, p.newtex / n,
             p.targets / n, p.rtups / n, p.shrinks / n, p.syncs / n, p.lates / n,
             (unsigned long long)p.shaders, (unsigned long long)p.psos);
        g_perf = Perf{};
        perf_start = PerfClock::now();
        perf_frames = 0;
    }
}

void D3D12Backend::Present(const Surface& front) {
    PerfScope perf_present{g_perf.present};
    if (cap_) {
        FinishCapture(front);
    } else if (g_capture.exchange(false) && CaptureOn()) {
        StartCapture();
    }
    Target* t = EnsureTarget(front, false);
    if (t && LatchCpuWrite(*t)) UploadTarget(*t, front);
    if (t) Resolve(*t);
    if (t) presented_.insert(t->data);
    out_.state = out_t_.res ? out_t_.state : out_.state;

    if (t) {
        DumpPresented(*t, "frame");
        SaveDumps();
    }
    // under temporal anti-aliasing the picture shown is the library's output
    Target* shown = t;
    // FS2_MV_DUMP=seconds (tests): the colour and the motion vectors of 3 presents, raw, for checking the motion
    static const double mv_dump_at = std::getenv("FS2_MV_DUMP") ? std::atof(std::getenv("FS2_MV_DUMP")) : -1;
    static const auto mv_dump_t0 = std::chrono::steady_clock::now();
    static int mv_dumped = 0;
    if (t && mv_dump_at >= 0 && mv_dumped < 3 && mv_.res && IsMain(t) &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - mv_dump_t0).count() >= mv_dump_at) {
        std::vector<uint8_t> col, mv;
        Transition(t->res.Get(), t->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(mv_.res.Get(), mv_.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (ReadBack(t->res.Get(), t->w, t->h, col) && ReadBack(mv_.res.Get(), mv_.w, mv_.h, mv)) {
            char name[96];
            snprintf(name, sizeof(name), "mvdump_%d_%ux%u_color.raw", mv_dumped, t->w, t->h);
            if (FILE* f = _wfopen((app::ExeDir() / name).c_str(), L"wb")) { fwrite(col.data(), 1, col.size(), f); fclose(f); }
            snprintf(name, sizeof(name), "mvdump_%d_%ux%u_mv.raw", mv_dumped, mv_.w, mv_.h);
            if (FILE* f = _wfopen((app::ExeDir() / name).c_str(), L"wb")) { fwrite(mv.data(), 1, mv.size(), f); fclose(f); }
        }
        mv_dumped++;
    }
    if (t && UpActive() && main_ds_ && IsMain(t) && DepthToR32(*main_ds_, depth32_))
        if (Target* o = Upscale(*t, depth32_, mv_, mask_, jit_x_, jit_y_, 1.0f)) shown = o;
    if (shown) Transition(shown->res.Get(), shown->state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    renders_ = 1;
    TimeStamp(1);
    Submit(false);
    DeliverReports();
    PutUp(shown, fence_value_);
    shown_wait_ = show_.fence_value;
    presents_++;
    presents_seen_.store(presents_);
    frame_++;
    ReleaseOldTextures();
    ResetFrame();
    if (diag::Perf()) LogPerf();
    ApplySettings();
}

// Not yet in the frame that turns the library on after MSAA: its surfaces are still multisampled, and neither the library
// nor the motion vectors can go with those.
bool D3D12Backend::UpActive() const {
    const std::string& u = app::Get().upscaler;
    return samples_ == 1 && !u.empty() && u != "off" && !up_failed_;
}

// a texture of this format and size, made again when either changes; rtv and uav as asked
bool D3D12Backend::EnsureAux(Aux& a, DXGI_FORMAT fmt, uint32_t w, uint32_t h, bool rtv, bool uav) {
    if (a.res && a.fmt == fmt && a.w == w && a.h == h) return true;
    if (a.res) Release(a.res);
    a.res.Reset();
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Flags = (rtv ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE) |
              (uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
    a.state = D3D12_RESOURCE_STATE_COMMON;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, a.state, nullptr, IID_PPV_ARGS(&a.res))))
        return false;
    a.fmt = fmt;
    a.w = w;
    a.h = h;
    if (rtv) {
        if (a.rtv == ~0u) {
            if (free_rtv_.empty()) return false;
            a.rtv = free_rtv_.back();
            free_rtv_.pop_back();
        }
        dev_->CreateRenderTargetView(a.res.Get(), nullptr, Cpu(rtv_heap_.Get(), a.rtv, rtv_inc_));
    }
    return true;
}

void D3D12Backend::CopyAux(Aux& from, Aux& to) {
    Transition(from.res.Get(), from.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(to.res.Get(), to.state, D3D12_RESOURCE_STATE_COPY_DEST);
    cl_->CopyResource(to.res.Get(), from.res.Get());
}

// the depth buffer as R32_FLOAT, which every library reads
bool D3D12Backend::DepthToR32(Target& ds, Aux& out) {
    static const char* kHlsl = R"(
Texture2D<float> d : register(t0);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float psmain(float4 p : SV_Position) : SV_Target { return d.Load(int3(p.xy, 0)); }
)";
    if (!EnsureAux(out, DXGI_FORMAT_R32_FLOAT, ds.w, ds.h, true, false)) return false;
    Transition(ds.res.Get(), ds.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(out.res.Get(), out.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* src[3] = {ds.res.Get(), nullptr, nullptr};
    DXGI_FORMAT fmt[3] = {DXGI_FORMAT_R24_UNORM_X8_TYPELESS, kBgra, kBgra};
    float p[8] = {};
    Pass(kHlsl, "psmain", DXGI_FORMAT_R32_FLOAT, Cpu(rtv_heap_.Get(), out.rtv, rtv_inc_), out.w, out.h, src, fmt, p, -1);
    return true;
}

// Halton 2 and 3 over 32 phases, centred on the pixel
void D3D12Backend::NextJitter() {
    auto halton = [](uint32_t i, uint32_t b) {
        float f = 1, r = 0;
        for (uint32_t n = i; n; n /= b) {
            f /= float(b);
            r += f * float(n % b);
        }
        return r;
    };
    jitter_n_ = jitter_n_ % 32 + 1;
    jit_x_ = halton(jitter_n_, 2) - 0.5f;
    jit_y_ = halton(jitter_n_, 3) - 0.5f;
}

// The menu's trial puts the last settings back. A saved upscaler that cannot run is turned off for this session, so
// that render scale and anti-aliasing work again instead of a small picture without either.
void D3D12Backend::UpscalerFailed() {
    up_bad_ = 0;
    if (app::video::deadline) {
        up_failed_ = true;
        return;
    }
    std::lock_guard lock(app::UiLock());
    LOGR("d3d12: %s turned off for this session", app::Get().upscaler.c_str());
    app::Get().upscaler = "off";
    up_failed_ = false;
    up_key_.clear();
}

// the library over the frame's inputs into out_, a target BlitFrame shows; null when it can't
Target* D3D12Backend::Upscale(Target& color, Aux& depth, Aux& motion, Aux& mask, float jx, float jy,
                              float motion_scale) {
    const app::Settings& set = app::Get();
    const bool frame = color.gw == guest_w_ && color.gh == guest_h_;
    // drawn before a settings change: shown as it is, not worth making the library for one picture of the old size
    const auto now_size = RasterDimensions(color.gw, color.gh, app::RenderScale(guest_h_), frame && WideFrame());
    if (color.w != now_size.w || color.h != now_size.h) return nullptr;
    // the output at the console picture's full scale on this output; the render is its mode's share of it
    float full = float(app::Output().height) / float(guest_h_);
    const auto [ow, oh] = RasterDimensions(color.gw, color.gh, full,
                                            wide_frame_ && frame);
    char key[160];
    snprintf(key, sizeof(key), "%s %s %ux%u %ux%u", set.upscaler.c_str(), set.upscaler_mode.c_str(), color.w, color.h, ow, oh);
    if (up_key_ != key) {
        Flush();
        up_.reset();
        up_key_ = key;
        std::string error;
        up_ = CreateUpscaler(set.upscaler, set.upscaler_mode, dev_.Get(), queue_.Get(), color.w, color.h, ow, oh, error);
        if (up_) LOGR("d3d12: %s anti-aliasing, %ux%u to %ux%u", up_->Name(), color.w, color.h, ow, oh);
        else LOGE("d3d12: %s anti-aliasing unavailable: %s", set.upscaler.c_str(), error.c_str());
        if (!up_) UpscalerFailed();
        Begin();
    }
    if (!up_ || !EnsureAux(out_, DXGI_FORMAT_R8G8B8A8_UNORM, ow, oh, false, true)) return nullptr;
    constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    Transition(color.res.Get(), color.state, kRead);
    Transition(depth.res.Get(), depth.state, kRead);
    Transition(motion.res.Get(), motion.state, kRead);
    Transition(mask.res.Get(), mask.state, kRead);
    Transition(out_.res.Get(), out_.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto now = std::chrono::steady_clock::now();
    UpscaleInputs in;
    in.color = color.res.Get();
    in.depth = depth.res.Get();
    in.motion = motion.res.Get();
    in.mask = mask.res.Get();
    in.output = out_.res.Get();
    in.render_w = color.w;
    in.render_h = color.h;
    in.out_w = ow;
    in.out_h = oh;
    // FS2_JSX / FS2_JSY / FS2_MVS (tests): signs of the jitter and the motion handed to the library
    static const float jsx = std::getenv("FS2_JSX") ? float(std::atof(std::getenv("FS2_JSX"))) : 1.0f;
    static const float jsy = std::getenv("FS2_JSY") ? float(std::atof(std::getenv("FS2_JSY"))) : 1.0f;
    static const float mvs = std::getenv("FS2_MVS") ? float(std::atof(std::getenv("FS2_MVS"))) : 1.0f;
    in.jitter_x = jx * jsx;
    in.jitter_y = jy * jsy;
    in.motion_scale = motion_scale * mvs;
    in.sharpness = float(set.upscaler_sharpness) / 100.0f;
    in.dt_ms = up_ms_ > 0 ? up_ms_ : float(std::chrono::duration<double, std::milli>(now - up_last_).count());
    up_ms_ = 0;
    up_last_ = now;
    bool ok = up_->Dispatch(cl_.Get(), in);
    // the library leaves its own pipeline and heaps bound
    Begin();
    if (!ok) {
        LOG_FIRST(4, "d3d12: %s dispatch failed", up_->Name());
        if (app::video::deadline || ++up_bad_ >= 8) UpscalerFailed();
        return nullptr;
    }
    up_bad_ = 0;
    Transition(out_.res.Get(), out_.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    out_t_ = Target{};
    out_t_.res = out_.res;
    out_t_.state = out_.state;
    out_t_.fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    out_t_.w = out_t_.gw = ow;
    out_t_.h = out_t_.gh = oh;
    return &out_t_;
}

// a copy of a finished picture, kept until it is shown; its number, -1 when there is no memory for it
int D3D12Backend::Keep(Target& t) {
    D3D12_RESOURCE_DESC d = t.res->GetDesc();
    if (d.SampleDesc.Count != 1) return -1;
    d.Flags = D3D12_RESOURCE_FLAG_NONE;
    auto fits = [&](const Kept& p) {
        if (!p.t.res) return false;
        D3D12_RESOURCE_DESC have = p.t.res->GetDesc();
        return have.Width == d.Width && have.Height == d.Height && have.Format == d.Format;
    };
    // the free one that went up longest ago: the latest may still be on its way
    size_t at = pictures_.size();
    for (size_t i = 0; i < pictures_.size(); i++) {
        if (pictures_[i].used) continue;
        if (at < pictures_.size()) {
            const bool a = fits(pictures_[i]), b = fits(pictures_[at]);
            if (a != b ? b : pictures_[i].shown >= pictures_[at].shown) continue;
        }
        at = i;
    }
    if (at == pictures_.size()) {
        if (at >= 24) return -1;
        pictures_.emplace_back();
    }
    Kept& p = pictures_[at];
    shown_wait_ = std::max(shown_wait_, p.shown);
    if (!fits(p)) {
        if (p.t.res) Release(p.t.res);
        p.t = Target{};
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&p.t.res))))
            return -1;
        p.t.state = D3D12_RESOURCE_STATE_COPY_DEST;
    }
    p.t.fmt = t.fmt;
    p.t.w = t.w;
    p.t.h = t.h;
    p.t.gw = t.gw;
    p.t.gh = t.gh;
    p.used = true;
    p.drawn = fence_value_ + 1;
    if (t.ms && t.ms_dirty) {
        ResolveColour(t, p.t.res.Get(), p.t.state);  // straight from the samples, without a step in between
    } else {
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(p.t.res.Get(), p.t.state, D3D12_RESOURCE_STATE_COPY_DEST);
        cl_->CopyResource(p.t.res.Get(), t.res.Get());
    }
    // read by the present list while the next frame's list is recorded: leave no transition to either
    Transition(p.t.res.Get(), p.t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return int(at);
}

// the picture through the upscaler when one is on, then kept
int D3D12Backend::Finish(Target& t, Aux& depth, Aux& motion, Aux& mask, float jx, float jy, float weight, bool up) {
    if (up && UpActive()) {
        // Motion runs from the frame before to this picture. The library wants it from the picture before.
        const float scale = (weight - up_weight_) / weight;
        up_ms_ = (weight - up_weight_) * 1000.0f / 60;
        if (out_t_.res) out_.state = out_t_.state;
        Target* o = Upscale(t, depth, motion, mask, jx, jy, scale);
        up_weight_ = weight;
        if (o) {
            int n = Keep(*o);
            out_.state = o->state;
            return n;
        }
    }
    return Keep(t);
}

// the GPU starts on what was recorded while the rest of the frame is
void D3D12Backend::Kick() {
    Submit(false);
    cl_->Reset(CurrentFrame().alloc.Get(), nullptr);
    Begin();
}

// The finished frame's front buffer is copied aside and replays may begin: false when a flush reused the upload
// ring this frame, so the uploads a replay would reuse are gone
bool D3D12Backend::HoldFrame(const Surface& front) {
    held_ok_ = false;
    renders_ = 1;
    if (ring_resets_ != frame_resets_ || cap_ || ext_) return false;
    Target* t = EnsureTarget(front, false);
    if (!t || !t->res) return false;
    if (LatchCpuWrite(*t)) UploadTarget(*t, front);
    presented_.insert(t->data);
    held_ = Keep(*t);
    if (held_ < 0) return false;
    held_ok_ = true;
    held_up_ = false;
    up_weight_ = 0;
    if (UpActive() && main_ds_ && IsMain(t) && mv_.res && mask_.res && DepthToR32(*main_ds_, held_depth_)) {
        EnsureAux(held_mv_, mv_.fmt, mv_.w, mv_.h, false, false);
        EnsureAux(held_mask_, mask_.fmt, mask_.w, mask_.h, false, false);
        CopyAux(mv_, held_mv_);
        CopyAux(mask_, held_mask_);
        held_jit_x_ = jit_x_;
        held_jit_y_ = jit_y_;
        held_up_ = true;
    }
    Kick();
    return true;
}

bool D3D12Backend::BeginReplay(float weight) {
    if (!held_ok_ || ring_resets_ != frame_resets_) return false;
    // room for the replay's constants, two uploads a draw, and its texture views
    if (CurrentFrame().used + geo_log_.size() * 8192 + (1ull << 20) > kUploadSize - kUploadReserve) return false;
    if (CurrentFrame().srv + geo_log_.size() * 8 + 64 > srv_per_) return false;
    NextJitter();
    replay_ = true;
    replay_seq_ = 0;
    replay_weight_ = weight;
    aux_id_++;
    renders_++;
    for (auto& [i, m] : prior_markers_) m.used = 0;
    bound_rt_ = bound_ds_ = nullptr;
    return true;
}

int D3D12Backend::EndReplay(const Surface& front) {
    replay_ = false;
    Target* t = EnsureTarget(front, false);
    if (!t || !t->res) return -1;
    DumpPresented(*t, "interp");
    const bool up = UpActive() && main_ds_ && IsMain(t) && mv_.res && mask_.res && DepthToR32(*main_ds_, depth32_);
    int n = Finish(*t, depth32_, mv_, mask_, jit_x_, jit_y_, replay_weight_, up);
    Kick();
    return n;
}

int D3D12Backend::KeepHeld() {
    if (!held_ok_) return -1;
    held_ok_ = false;
    Target t = pictures_[size_t(held_)].t;
    DumpPresented(t, "real");
    bool moved = t.state != pictures_[size_t(held_)].t.state;
    int n = -1;
    if (held_up_ && UpActive()) {
        n = Finish(t, held_depth_, held_mv_, held_mask_, held_jit_x_, held_jit_y_, 1, true);
        moved = true;
    }
    Kept& held = pictures_[size_t(held_)];
    held.t.state = t.state;
    if (n >= 0) held.used = false;
    if (moved) held.drawn = fence_value_ + 1;  // this list still changes its state
    Transition(held.t.res.Get(), held.t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return n >= 0 ? n : held_;
}

void D3D12Backend::EndFrame() {
    PerfScope perf_present{g_perf.present};
    if (held_ok_) DropPicture(held_);
    held_ok_ = false;
    SaveDumps();
    TimeStamp(1);
    Submit(false);
    DeliverReports();
    presents_++;
    presents_seen_.store(presents_);
    frame_++;
    ReleaseOldTextures();
    ResetFrame();
    if (diag::Perf()) LogPerf();
    ApplySettings();
}

// The present list has its own allocators, uploads, views and fence, so a picture can go up between two draws of the
// next frame without touching that frame's list. Swapped in, every helper records into it.
void D3D12Backend::SwapLists() {
    std::swap(queue_, show_.queue);
    std::swap(cl_, show_.cl);
    std::swap(fence_, show_.fence);
    std::swap(fence_value_, show_.fence_value);
    std::swap(frames_, show_.frames);
    std::swap(frame_, show_.frame);
    std::swap(upload_size_, show_.upload_size);
    std::swap(srv_base_, show_.srv_base);
    std::swap(srv_per_, show_.srv_per);
    std::swap(bound_rt_, show_.bound_rt);
    std::swap(bound_ds_, show_.bound_ds);
    std::swap(ring_resets_, show_.ring_resets);
    showing_ = !showing_;
}

void D3D12Backend::ShowPicture(int n) {
    if (n < 0 || size_t(n) >= pictures_.size() || !pictures_[size_t(n)].used) return;
    PerfScope perf_present{g_perf.present};
    Kept& picture = pictures_[size_t(n)];
    PutUp(&picture.t, picture.drawn);
    picture.shown = show_.fence_value;
}

// Draws a finished picture to the screen, or black without one, once the drawing queue's fence has reached `drawn`.
void D3D12Backend::PutUp(Target* t, uint64_t drawn) {
    SwapLists();
    Frame& f = CurrentFrame();
    if (f.fence && fence_->GetCompletedValue() < f.fence) WaitFence(f.fence);
    ReadStamps();
    f.alloc->Reset();
    f.garbage.clear();
    f.used = 0;
    f.srv = 0;
    cl_->Reset(f.alloc.Get(), nullptr);
    Begin();
    ResizeSwap();
    TimeStamp(0);
    if (ramp_dirty_) UploadGammaRamp();
    Transition(lut_.Get(), lut_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    DrawFrame(t, swap_->GetCurrentBackBufferIndex());
    if (t) Transition(t->res.Get(), t->state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    TimeStamp(1);
    queue_->Wait(show_.fence.Get(), drawn);
    Submit(false);
    auto perf_swap = PerfClock::now();
    CheckPresent(dev_.Get(), SwapPresent());
    g_perf.swap += PerfMs(perf_swap);
    frame_++;
    SwapLists();
    CountFps();
}

// Only the present list and later frames touch it. A later one that takes its place waits for that list.
void D3D12Backend::DropPicture(int n) {
    if (n >= 0 && size_t(n) < pictures_.size()) pictures_[size_t(n)].used = false;
}

// the GPU's clock at a list's first command and after its last; read when the frame's slot comes round again
void D3D12Backend::TimeStamp(int which) {
    Timed& list = timed_[showing_];
    if (!stamp_heap_ || (which && !list.open)) return;
    list.open = !which;
    UINT at = UINT(frame_ % kFrames + (showing_ ? kFrames : 0)) * 2 + UINT(which);
    cl_->EndQuery(stamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, at);
    if (which) {
        cl_->ResolveQueryData(stamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, at - 1, 2, stamp_rb_[showing_].Get(),
                              (at - 1) * 8);
        list.renders[frame_ % kFrames] = showing_ ? 1 : ring_resets_ == frame_resets_ ? renders_ : 0;
    }
}

void D3D12Backend::ReadStamps() {
    Timed& list = timed_[showing_];
    uint32_t& renders = list.renders[frame_ % kFrames];
    if (!renders || !stamps_[showing_]) return;
    const uint64_t* t = stamps_[showing_] + (frame_ % kFrames + (showing_ ? kFrames : 0)) * 2;
    if (t[1] > t[0] && stamp_hz_) {
        uint64_t took = t[1] - t[0];
        if (showing_) {
            std::copy_n(t, 2, went_up_[went_up_n_++ % std::size(went_up_)]);
        } else {
            // the drawing stood still while a picture went up
            for (const auto& up : went_up_) {
                const uint64_t from = std::max(t[0], up[0]), to = std::min(t[1], up[1]);
                if (to > from) took -= std::min(took, to - from);
            }
        }
        double ms = double(took) * 1000 / double(stamp_hz_) / renders;
        if (ms < 100) list.ms += (ms - list.ms) * 0.1;
    }
    renders = 0;
}

void D3D12Backend::DumpPresented(Target& t, const char* kind) {
    TracePicture(t,kind);
    // FS2_INTERP_DUMP=seconds after start: the next 8 presented pictures
    static const double at = [] {
        const char* v = std::getenv("FS2_INTERP_DUMP");
        return v ? std::atof(v) : -1.0;
    }();
    static const auto start = std::chrono::steady_clock::now();
    bool interp = !std::strcmp(kind, "interp");
    if (at < 0 || std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < at || dump_n_ >= 24)
        return;
    uint64_t n = dump_n_++;
    std::error_code ec;
    cap_dir_ = app::ExeDir() / "interp_dump";
    std::filesystem::create_directories(cap_dir_, ec);
    char name[48];
    snprintf(name, sizeof(name), "%06llu_%s", (unsigned long long)n, interp ? "interp" : kind);
    // Saving waits for the GPU and starts the upload ring over, which would end this frame's replays.
    if (int kept = Keep(t); kept >= 0) dumps_.push_back({kept, name});
}

void D3D12Backend::SaveDumps() {
    for (auto& [kept, name] : dumps_) {
        CapSave(pictures_[size_t(kept)].t, name.c_str());
        DropPicture(kept);
    }
    dumps_.clear();
}

void D3D12Backend::ApplySettings() {
    float want = app::RenderScale(guest_h_);
    bool remake = ext_ && ext_->Settings();
    unsigned samples = RequestedSamples();
    const bool wide = WideFrame();
    if (std::fabs(want - scale_) > 1e-4f || wide != wide_frame_ || remake || samples != samples_) {
        wide_frame_ = wide;
        samples_ = samples;
        LOGR("AA: %s, %u raster samples", app::video::AaName(app::Get()).c_str(), samples_);
        Flush();
        WaitShown();
        for (auto& [key, tg] : targets_) {
            (tg.depth ? free_dsv_ : free_rtv_).push_back(tg.view);
            if (tg.resolve_view != ~0u) free_dsv_.push_back(tg.resolve_view);
        }
        main_ds_ = draw_rt_ = draw_ds_ = nullptr;
        targets_.clear();
        scale_ = want;
        if (ext_) ext_->Reset(*this);
        bound_rt_ = bound_ds_ = nullptr;
    }
    PreparePipelines();
}

// the target resolved, then shrunk with o when it is not guest sized BGRA; res null on failure
D3D12Backend::CopySource D3D12Backend::PrepareCopySource(Target& t, const ShrinkOptions& o) {
    Resolve(t);
    CopySource out{t.res.Get(), nullptr};
    if (t.w != t.gw || t.h != t.gh || t.fmt != kBgra) {
        out.down = Shrink(t.res.Get(), t.state, t.fmt, t.gw, t.gh, o);
        out.res = out.down.Get();
    } else {
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    return out;
}

// long unused: the title freed it and other data is at this address now
bool D3D12Backend::TargetStale(uint32_t data) const {
    auto it = target_used_.find(data);
    uint64_t used = it == target_used_.end() ? 0 : it->second;
    return frame_ - used > kStaleFrames;
}

// the CPU reads a surface the GPU drew: bring the pixels back
void D3D12Backend::Sync(uint32_t data, uint32_t) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || !it->second.drawn || TargetStale(data)) return;
    PerfScope perf_sync{g_perf.sync};
    g_perf.syncs++;
    if (diag::Perf()) {
        LOG_FIRST(16, "perf: read-back of %08X (%ux%u guest, %ux%u host)", data, it->second.gw, it->second.gh,
                  it->second.w, it->second.h);
    }
    Target& t = it->second;
    // src.down, when there is one, stays alive until ReadBack is done
    CopySource src = PrepareCopySource(t, {});
    if (!src.res) return;
    std::vector<uint8_t> px;
    if (!ReadBack(src.res, t.gw, t.gh, px)) return;
    uint8_t* guest = static_cast<uint8_t*>(kernel::HostPtr(data));
    if (Linear32(t)) {
        // the pitch rounds to 64 bytes
        uint32_t pitch = GuestPitch(t.gw);
        for (uint32_t y = 0; y < t.gh; y++) std::memcpy(guest + size_t(y) * pitch, &px[size_t(y) * t.gw * 4], t.gw * 4);
        t.read = std::move(px);
    } else {
        // Changed and LatchCpuChanges compare 32 bit rows: MemSig alone tells a CPU write here
        EncodeLevel(t.guest, px.data(), t.gw * 4, guest);
        t.read.clear();
    }
    t.drawn = false;
    t.sig = MemSig(t.data, t.bytes);
}

// A NOOVERWRITE lock: the console reads whatever the GPU has finished, so a surface locked every frame gets the newest
// finished copy (a frame or two old) and the CPU never waits on the GPU; one locked now and then still waits in Sync
void D3D12Backend::SyncLate(uint32_t data) {
    if (!DeliverLate(data)) Sync(data, 0);
    RecordLate(data);
}

bool D3D12Backend::DeliverLate(uint32_t data) {
    std::lock_guard lock(late_lock_);
    auto it = late_.find(data);
    if (it == late_.end()) return false;
    Late& l = it->second;
    uint64_t done = drawing_->GetCompletedValue();
    uint64_t now = presents_seen_.load();
    int best = -1;
    for (int i = 0; i < kFrames; i++) {
        bool finished = l.fence[i] && l.fence[i] <= done;
        bool recent = now - l.frame[i] <= uint64_t(kFrames) + 1;
        bool newest = best < 0 || l.fence[i] > l.fence[best];
        if (finished && recent && newest) best = i;
    }
    if (best < 0) {
        if (diag::Perf()) {
            LOG_FIRST(16, "perf: late %08X nothing finished: done %llu now %llu, slots %llu/%llu %llu/%llu %llu/%llu",
                      data, (unsigned long long)done, (unsigned long long)now, (unsigned long long)l.fence[0],
                      (unsigned long long)l.frame[0], (unsigned long long)l.fence[1], (unsigned long long)l.frame[1],
                      (unsigned long long)l.fence[2], (unsigned long long)l.frame[2]);
        }
        return false;
    }
    if (l.fence[best] > l.delivered) {
        uint8_t* p = nullptr;
        // the last row is not padded to the pitch: a range to the end of the pitch fails to map
        D3D12_RANGE rr{0, size_t(l.row_pitch) * (l.gh - 1) + l.gw * 4};
        if (FAILED(l.rb[best]->Map(0, &rr, reinterpret_cast<void**>(&p)))) return false;
        uint8_t* dst = static_cast<uint8_t*>(kernel::HostPtr(data));
        if (Format(l.guest.format).bits == 32 && l.guest.linear) {
            uint32_t pitch = GuestPitch(l.gw);
            for (uint32_t y = 0; y < l.gh; y++) std::memcpy(dst + size_t(y) * pitch, p + size_t(y) * l.row_pitch, l.gw * 4);
        } else {
            EncodeLevel(l.guest, p, l.row_pitch, dst);
        }
        D3D12_RANGE none{0, 0};
        l.rb[best]->Unmap(0, &none);
        l.delivered = l.fence[best];
    }
    return true;
}

// a slot set for another size: its buffers go with the frame
void D3D12Backend::ResetLate(Late& l, const Target& t) {
    auto& garbage = CurrentFrame().garbage;
    for (auto& r : l.rb) {
        if (r) garbage.push_back(r);
    }
    if (l.down) garbage.push_back(l.down);
    l = Late{};
    l.gw = t.gw;
    l.gh = t.gh;
}

// the target as a guest sized BGRA copy source, shrunk into l.down when it is not one already
ID3D12Resource* D3D12Backend::PrepareLateSource(Target& t, Late& l) {
    ShrinkOptions reuse{.into = l.down.Get(), .into_state = l.down_state};
    CopySource src = PrepareCopySource(t, reuse);
    if (src.down) {
        l.down = src.down;
        l.down_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    }
    return src.res;
}

// src into the readback buffer of the slot, made on first use
void D3D12Backend::RecordLateCopy(Late& l, uint32_t slot, ID3D12Resource* src) {
    D3D12_RESOURCE_DESC rd = src->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size;
    UINT64 bytes;
    dev_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_size, &bytes);
    if (!l.rb[slot]) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd = BufferDesc(bytes);
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&l.rb[slot])))) {
            return;
        }
    }
    D3D12_TEXTURE_COPY_LOCATION dl{l.rb[slot].Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dl.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION sl{src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    l.row_pitch = fp.Footprint.RowPitch;
    l.fence[slot] = fence_value_ + 1;  // the next Submit carries it
    l.frame[slot] = presents_;
    l.next = (slot + 1) % kFrames;
}

void D3D12Backend::RecordLate(uint32_t data) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || TargetStale(data)) return;
    Target& t = it->second;
    PerfScope perf_sync{g_perf.sync};
    g_perf.lates++;
    // what DeliverLate or Sync left in guest memory is no CPU write to upload back
    t.sig = MemSig(t.data, t.bytes);
    t.read.clear();
    std::lock_guard lock(late_lock_);
    Late& l = late_[data];
    if (l.gw != t.gw || l.gh != t.gh) {
        if (diag::Perf()) LOG_FIRST(16, "perf: late %08X ring reset, %ux%u -> %ux%u", data, l.gw, l.gh, t.gw, t.gh);
        ResetLate(l, t);
    }
    l.guest = t.guest;
    // a copy for a later lock, unless the GPU is a whole ring behind
    uint32_t slot = l.next;
    if (l.fence[slot] > fence_->GetCompletedValue()) return;
    ID3D12Resource* src = PrepareLateSource(t, l);
    if (!src) return;
    RecordLateCopy(l, slot, src);
}

// filters src into a new w x h target, left as a copy source
ComPtr<ID3D12Resource> D3D12Backend::Shrink(ID3D12Resource* src, D3D12_RESOURCE_STATES& st, DXGI_FORMAT fmt,
                                            uint32_t w, uint32_t h, const ShrinkOptions& o) {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_B8G8R8A8_UNORM, w, h);
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = td.Format;
    ComPtr<ID3D12Resource> down = o.into;
    D3D12_RESOURCE_STATES down_state = o.into ? o.into_state : D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_perf.shrinks++;
    if (free_rtv_.empty()) return nullptr;
    if (down) {
        Transition(down.Get(), down_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    } else if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td,
                                                    D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&down)))) {
        return nullptr;
    }
    // borrows the next free view without taking it, only for this recording
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Cpu(rtv_heap_.Get(), free_rtv_.back(), rtv_inc_);
    dev_->CreateRenderTargetView(down.Get(), nullptr, rh);
    Transition(src, st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    SetBlitTarget(rh, w, h);
    float uv[4] = {0, 0, 1, 1};
    Blit(src, fmt, uv, {.alpha = true, .taps = o.taps, .mul = o.mul});
    Transition(down.Get(), down_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    return down;
}

// a BGRA copy source to the CPU, rows packed; waits for the GPU
bool D3D12Backend::ReadBack(ID3D12Resource* res, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
    D3D12_RESOURCE_DESC rd = res->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size;
    UINT64 bytes;
    dev_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_size, &bytes);
    ComPtr<ID3D12Resource> rb;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd = BufferDesc(bytes);
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&rb)))) {
        return false;
    }
    D3D12_TEXTURE_COPY_LOCATION dl{rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dl.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION sl{res, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    Flush();
    uint8_t* p = nullptr;
    rb->Map(0, nullptr, reinterpret_cast<void**>(&p));
    out.resize(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y++) std::memcpy(&out[size_t(y) * w * 4], p + size_t(y) * fp.Footprint.RowPitch, w * 4);
    rb->Unmap(0, nullptr);
    return true;
}

// BMP file and info header: byte offsets of the fields CapSave writes
constexpr int kBmpHeaderBytes = 54;
constexpr int kBmpFileSize = 2;
constexpr int kBmpPixelOffset = 10;
constexpr int kBmpInfoSize = 14;
constexpr int kBmpWidth = 18;
constexpr int kBmpHeight = 22;  // negative: rows top down
constexpr int kBmpPlanes = 26;
constexpr int kBmpBitCount = 28;
constexpr int kBmpImageSize = 34;
constexpr uint32_t kBmpInfoBytes = 40;

void D3D12Backend::CapSave(const CapImage& img, const char* name) {
    ComPtr<ID3D12Resource> down = Shrink(img.res, *img.state, img.fmt, img.w, img.h, {.mul = img.mul});
    std::vector<uint8_t> px;
    if (!down || !ReadBack(down.Get(), img.w, img.h, px)) return;
    FILE* f = _wfopen((cap_dir_ / (std::string(name) + ".bmp")).c_str(), L"wb");
    if (!f) return;
    uint8_t hd[kBmpHeaderBytes] = {'B', 'M'};  // BITMAPFILEHEADER and BITMAPINFOHEADER, top down 32 bit
    auto put = [&](int o, uint32_t v) { std::memcpy(hd + o, &v, 4); };
    put(kBmpFileSize, kBmpHeaderBytes + uint32_t(px.size()));
    put(kBmpPixelOffset, kBmpHeaderBytes);
    put(kBmpInfoSize, kBmpInfoBytes);
    put(kBmpWidth, img.w);
    put(kBmpHeight, uint32_t(-int32_t(img.h)));
    hd[kBmpPlanes] = 1;
    hd[kBmpBitCount] = 32;
    put(kBmpImageSize, uint32_t(px.size()));
    fwrite(hd, 1, kBmpHeaderBytes, f);
    fwrite(px.data(), 1, px.size(), f);
    fclose(f);
}

void D3D12Backend::CapSave(Target& t, const char* name) {
    DXGI_FORMAT fmt = t.depth ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS : t.fmt;
    float mul = t.depth ? 1 : t.range;
    CapSave({.res = t.res.Get(), .state = &t.state, .fmt = fmt, .w = t.gw, .h = t.gh, .mul = mul}, name);
}

// the frame moves to another target: save the one it leaves
void D3D12Backend::CapStep(const Surface& rt) {
    uint32_t d = rt.header ? mem::VirtualFromPhysical(rt.data) : 0;
    if (d == cap_rt_) return;
    auto it = targets_.find(TargetMapKey(cap_rt_, false));
    if (cap_rt_ && it != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X", cap_i_, cap_rt_);
        CapSave(it->second, name);
    }
    auto z = targets_.find(TargetMapKey(cap_rt_, true));
    if (cap_rt_ && z != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X_z", cap_i_, cap_rt_);
        CapSave(z->second, name);
    }
    cap_rt_ = d;
}

void D3D12Backend::Capture(Target& t, const char* tag, float mul) {
    if (!cap_) return;
    char name[32];
    snprintf(name, sizeof(name), "%04u_%s_%08X", cap_i_, tag, t.data);
    CapSave({.res = t.res.Get(), .state = &t.state, .fmt = t.fmt, .w = t.gw, .h = t.gh, .mul = mul}, name);
}

void D3D12Backend::SetGamma(const uint8_t* ramp) {
    std::memcpy(ramp_, ramp, sizeof(ramp_));
    ramp_dirty_ = true;
}

}  // namespace

std::unique_ptr<Backend> CreateBackend() { return std::make_unique<D3D12Backend>(); }

}  // namespace gpu
