// Shader code shared between threads. With "blob" it runs the same load on a blob of d3dcompiler_47.dll, to show why
// the game does not share those: shader_code.exe [blob]. Link with d3dcompiler.
#undef NDEBUG
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3dcompiler.h>

#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "gpu/shader_code.h"

using Microsoft::WRL::ComPtr;

// copies and releases it on several threads; returns how far the count is off afterwards
static long Share(ID3DBlob* b) {
    constexpr int kThreads = 8, kTimes = 1000000;
    constexpr ULONG kSpare = 100000000;  // a wrong count must not free it during the test
    for (ULONG i = 0; i < kSpare; i++) b->AddRef();
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; t++)
        threads.emplace_back([b] {
            for (int i = 0; i < kTimes; i++) ComPtr<ID3DBlob> copy(b);
        });
    for (auto& t : threads) t.join();
    b->AddRef();
    const long off = long(b->Release()) - long(1 + kSpare);
    if (!off) for (ULONG i = 0; i < kSpare; i++) b->Release();
    return off;
}

int main(int argc, char** argv) {
    const char data[] = "DXBC code";
    if (argc > 1 && !std::strcmp(argv[1], "blob")) {
        ID3DBlob* b = nullptr;  // left alone afterwards, its count cannot be trusted
        assert(SUCCEEDED(D3DCreateBlob(sizeof(data), &b)));
        std::printf("d3dcompiler blob: count off by %ld\n", Share(b));
        return 0;
    }
    ComPtr<ID3DBlob> code = gpu::ShaderCode::Copy(data, sizeof(data));
    assert(code->GetBufferSize() == sizeof(data) && !std::memcmp(code->GetBufferPointer(), data, sizeof(data)));
    ComPtr<IUnknown> unknown;
    ComPtr<ID3DBlob> same;
    assert(SUCCEEDED(code.As(&unknown)) && SUCCEEDED(unknown.As(&same)) && same == code);
    ComPtr<IDispatch> other;
    assert(code.As(&other) == E_NOINTERFACE && !other);
    unknown.Reset();
    same.Reset();
    assert(Share(code.Get()) == 0);
    assert(code.Detach()->Release() == 0);
    std::puts("Shader code tests passed");
}
