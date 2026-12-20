#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <d3d11.h>
#include <d3d10.h>
#include <wrl/client.h>
#include <cstring>
using Microsoft::WRL::ComPtr;
struct Stream {
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11Device> device;
    bool mf = false, com = false;
    ~Stream() {
        reader.Reset();
        manager.Reset();
        device.Reset();
        if (mf)
            MFShutdown();
        if (com)
            CoUninitialize();
    }
    bool open(const wchar_t *name, bool gpu) {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        com = SUCCEEDED(hr);
        if (!com && hr != RPC_E_CHANGED_MODE)
            return false;
        mf = SUCCEEDED(MFStartup(MF_VERSION));
        if (!mf)
            return false;
        ComPtr<IMFAttributes> at;
        if (FAILED(MFCreateAttributes(&at, 6)))
            return false;
        at->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        if (gpu) {
            UINT token;
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                         D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                         nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)))
                return false;
            ComPtr<ID3D10Multithread> mt;
            if (FAILED(device.As(&mt)))
                return false;
            mt->SetMultithreadProtected(TRUE);
            if (FAILED(MFCreateDXGIDeviceManager(&token, &manager)) ||
                FAILED(manager->ResetDevice(device.Get(), token)))
                return false;
            at->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.Get());
            at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        }
        if (FAILED(MFCreateSourceReaderFromURL(name, at.Get(), &reader)))
            return false;
        const DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        if (FAILED(reader->SetStreamSelection(video, TRUE)))
            return false;
        ComPtr<IMFMediaType> fmt;
        if (FAILED(MFCreateMediaType(&fmt)))
            return false;
        fmt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        fmt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        if (FAILED(reader->SetCurrentMediaType(video, nullptr, fmt.Get())))
            return false;
        ComPtr<IMFMediaType> out;
        UINT32 w, h, n, d;
        return SUCCEEDED(reader->GetCurrentMediaType(video, &out)) &&
               SUCCEEDED(MFGetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, &w, &h)) && w == 1920 && h == 1080 &&
               SUCCEEDED(MFGetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, &n, &d)) && n == 30000 && d == 1001;
    }
    int next(unsigned char *dst) {
        for (int tries = 0; tries < 12; tries++) {
            DWORD flags = 0;
            ComPtr<IMFSample> sm;
            if (FAILED(
                    reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, nullptr, &sm)) ||
                flags & MF_SOURCE_READERF_ERROR)
                return 0;
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                ComPtr<IMFMediaType> current;
                UINT32 w, h;
                if (FAILED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current)) ||
                    FAILED(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w != 1920 || h != 1080)
                    return 0;
            }
            if (!sm) {
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
                    return 0;
                continue;
            }
            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(sm->GetBufferByIndex(0, &buf)))
                return 0;
            ComPtr<IMF2DBuffer> surface;
            ComPtr<IMFDXGIBuffer> dx;
            if (FAILED(buf.As(&surface)))
                return 0;
            BYTE *row;
            LONG stride;
            if (FAILED(surface->Lock2D(&row, &stride)))
                return 0;
            if (!row || (stride < 7680 && stride > -7680)) {
                surface->Unlock2D();
                return 0;
            }
            for (int y = 0; y < 1080; y++)
                memcpy(dst + y * 7680, row + y * stride, 7680);
            surface->Unlock2D();
            return SUCCEEDED(buf.As(&dx)) ? 2 : 1;
        }
        return 0;
    }
};
extern "C" __declspec(dllexport) Stream *MovieOpen(const wchar_t *file, int hw) {
    auto s = new Stream;
    if (s->open(file, hw != 0))
        return s;
    delete s;
    return nullptr;
}
extern "C" __declspec(dllexport) int MovieNext(Stream *s, unsigned char *dst) { return s->next(dst); }
extern "C" __declspec(dllexport) void MovieClose(Stream *s) { delete s; }
