#pragma once
#include <windows.h>
#include <d3dcommon.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace gpu {

// Compiled shader code that threads may share. The blobs d3dcompiler_47.dll makes count their references without
// atomics: two threads copying or releasing one at the same moment can free it while it is still in use.
class ShaderCode final : public ID3DBlob {
public:
    static Microsoft::WRL::ComPtr<ID3DBlob> Copy(const void* p, size_t n) {
        Microsoft::WRL::ComPtr<ID3DBlob> code;
        code.Attach(new ShaderCode(p, n));
        return code;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != __uuidof(IUnknown) && id != __uuidof(ID3DBlob)) return E_NOINTERFACE;
        AddRef();
        *out = static_cast<ID3DBlob*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (!left) delete this;
        return left;
    }
    void* STDMETHODCALLTYPE GetBufferPointer() override { return bytes_.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return bytes_.size(); }

private:
    ShaderCode(const void* p, size_t n) : bytes_(static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n) {}
    ~ShaderCode() = default;

    std::atomic<ULONG> refs_{1};
    std::vector<uint8_t> bytes_;
};

}  // namespace gpu
