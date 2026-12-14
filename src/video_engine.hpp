#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>

namespace akwall {

// Computes centered aspect-fill normalized source crop rect in [0..1]
// so any video aspect ratio fills the target display without stretching.
inline MFVideoNormalizedRect ComputeCoverSourceRect(
    uint32_t vidW, uint32_t vidH, int outW, int outH) {
    MFVideoNormalizedRect rc{ 0.0f, 0.0f, 1.0f, 1.0f };
    if (vidW == 0 || vidH == 0 || outW <= 0 || outH <= 0) return rc;

    const float vidAr = static_cast<float>(vidW) / static_cast<float>(vidH);
    const float outAr = static_cast<float>(outW) / static_cast<float>(outH);
    if (std::fabs(vidAr - outAr) < 0.002f) return rc;

    if (vidAr > outAr) {
        const float keepW = outAr / vidAr;
        const float mx = (1.0f - keepW) * 0.5f;
        rc.left  = mx;
        rc.right = 1.0f - mx;
    } else {
        const float keepH = vidAr / outAr;
        const float my = (1.0f - keepH) * 0.5f;
        rc.top    = my;
        rc.bottom = 1.0f - my;
    }
    return rc;
}

class MediaEngineNotify final : public IMFMediaEngineNotify {
public:
    MediaEngineNotify(HWND targetHwnd, UINT notifyMsg)
        : m_hwnd(targetHwnd), m_msg(notifyMsg) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IMFMediaEngineNotify)) {
            *ppv = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const long c = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (c == 0) { delete this; return 0; }
        return static_cast<ULONG>(c);
    }

    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR param1, DWORD param2) override {
        if (m_hwnd && IsWindow(m_hwnd)) {
            PostMessageW(m_hwnd, m_msg, static_cast<WPARAM>(event), static_cast<LPARAM>(param1 ^ param2));
        }
        return S_OK;
    }

private:
    ~MediaEngineNotify() = default;
    std::atomic<long> m_refCount{1};
    HWND m_hwnd = nullptr;
    UINT m_msg = 0;
};

class VideoWallpaperEngine {
public:
    bool Init(HWND hostHwnd, int width, int height, HWND eventHwnd, UINT eventMsg) {
        m_hostHwnd = hostHwnd;
        m_width = std::max(width, 1);
        m_height = std::max(height, 1);
        m_eventHwnd = eventHwnd;
        m_eventMsg = eventMsg;

        if (!m_mfStarted) {
            if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) return false;
            m_mfStarted = true;
        }

        if (!InitD3D11AndSwapChain()) return false;
        if (!InitMediaEngine()) return false;
        return true;
    }

    ~VideoWallpaperEngine() {
        Shutdown();
    }

    void Shutdown() {
        if (m_engine) {
            m_engine->Shutdown();
            m_engine->Release();
            m_engine = nullptr;
        }
        if (m_notify) {
            m_notify->Release();
            m_notify = nullptr;
        }
        if (m_dxgiMgr) {
            m_dxgiMgr->Release();
            m_dxgiMgr = nullptr;
        }
        if (m_swapChain) {
            m_swapChain->Release();
            m_swapChain = nullptr;
        }
        if (m_ctx) {
            m_ctx->Release();
            m_ctx = nullptr;
        }
        if (m_device) {
            m_device->Release();
            m_device = nullptr;
        }
        if (m_mfStarted) {
            MFShutdown();
            m_mfStarted = false;
        }
        m_ready = false;
        m_hasFirstFrame = false;
    }

    bool Resize(int width, int height) {
        if (!m_swapChain || width <= 0 || height <= 0) return false;
        if (width == m_width && height == m_height) return true;
        m_width = width;
        m_height = height;
        if (FAILED(m_swapChain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0))) {
            return false;
        }
        if (m_engine && m_ready) {
            RenderFrameNow();
        }
        return true;
    }

    bool LoadVideo(const std::wstring& path) {
        if (!m_engine || path.empty()) return false;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

        m_currentPath = path;
        m_ready = false;
        m_hasFirstFrame = false;
        m_vidW = 0;
        m_vidH = 0;

        m_engine->Pause();
        m_engine->SetMuted(TRUE);
        m_engine->SetLoop(TRUE);
        m_engine->SetAutoPlay(TRUE);

        BSTR bstr = SysAllocString(path.c_str());
        if (!bstr) return false;
        HRESULT hr = m_engine->SetSource(bstr);
        SysFreeString(bstr);
        if (FAILED(hr)) return false;

        m_engine->Load();
        return true;
    }

    void OnMediaEngineEvent(DWORD event) {
        if (!m_engine) return;
        switch (event) {
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
        case MF_MEDIA_ENGINE_EVENT_FORMATCHANGE:
            RefreshVideoSize();
            break;
        case MF_MEDIA_ENGINE_EVENT_CANPLAY:
        case MF_MEDIA_ENGINE_EVENT_CANPLAYTHROUGH:
            m_ready = true;
            RefreshVideoSize();
            if (!m_paused) {
                m_engine->Play();
            }
            break;
        case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
            m_ready = true;
            RefreshVideoSize();
            RenderFrameNow();
            if (m_paused) {
                m_engine->Pause();
                TrimWorkingSet();
            } else {
                m_engine->Play();
            }
            break;
        case MF_MEDIA_ENGINE_EVENT_ERROR:
            m_ready = false;
            break;
        default:
            break;
        }
    }

    void SetPaused(bool paused) {
        if (m_paused == paused) return;
        m_paused = paused;
        if (!m_engine || !m_ready) return;

        if (paused) {
            m_engine->Pause();
            TrimWorkingSet();
        } else {
            m_engine->Play();
            TickAndRender();
        }
    }

    // Advances & renders a frame only when MediaFoundation signals a new presentation timestamp.
    // Returns true if a new frame was presented.
    bool TickAndRender() {
        if (!m_engine || !m_ready || m_paused) return false;
        LONGLONG pts = 0;
        if (m_engine->OnVideoStreamTick(&pts) == S_OK) {
            return RenderFrameNow();
        }
        return false;
    }

    bool IsPaused() const { return m_paused; }
    bool IsReady() const { return m_ready; }
    bool HasFirstFrame() const { return m_hasFirstFrame; }
    uint32_t VideoWidth() const { return m_vidW; }
    uint32_t VideoHeight() const { return m_vidH; }
    const std::wstring& CurrentPath() const { return m_currentPath; }

private:
    void RefreshVideoSize() {
        if (!m_engine) return;
        DWORD w = 0, h = 0;
        if (SUCCEEDED(m_engine->GetNativeVideoSize(&w, &h)) && w > 0 && h > 0) {
            m_vidW = w;
            m_vidH = h;
        }
    }

    static void TrimWorkingSet() {
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    }

    bool InitD3D11AndSwapChain() {
        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
        };
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            &m_device, nullptr, &m_ctx);
        if (FAILED(hr) || !m_device) {
            // Fallback without VIDEO_SUPPORT flag if driver rejects it
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                &m_device, nullptr, &m_ctx);
            if (FAILED(hr) || !m_device) return false;
        }

        ID3D10Multithread* mt = nullptr;
        if (SUCCEEDED(m_device->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void**>(&mt))) && mt) {
            mt->SetMultithreadProtected(TRUE);
            mt->Release();
        }

        IDXGIDevice* dxgiDev = nullptr;
        if (FAILED(m_device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDev))) || !dxgiDev) {
            return false;
        }
        IDXGIAdapter* adapter = nullptr;
        dxgiDev->GetAdapter(&adapter);
        IDXGIFactory2* factory = nullptr;
        if (adapter) {
            adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory));
            adapter->Release();
        }
        dxgiDev->Release();
        if (!factory) return false;

        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width       = static_cast<UINT>(m_width);
        sd.Height      = static_cast<UINT>(m_height);
        sd.Format      = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;

        hr = factory->CreateSwapChainForHwnd(m_device, m_hostHwnd, &sd, nullptr, nullptr, &m_swapChain);
        factory->Release();
        if (FAILED(hr) || !m_swapChain) return false;

        // Clear initial swap chain frame to deep dark slate to prevent white flash before first video frame
        ID3D11Texture2D* bb = nullptr;
        if (SUCCEEDED(m_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) && bb) {
            ID3D11RenderTargetView* rtv = nullptr;
            if (SUCCEEDED(m_device->CreateRenderTargetView(bb, nullptr, &rtv)) && rtv) {
                const float initCol[4] = { 0.04f, 0.05f, 0.07f, 1.0f };
                m_ctx->ClearRenderTargetView(rtv, initCol);
                m_swapChain->Present(0, 0);
                rtv->Release();
            }
            bb->Release();
        }
        return true;
    }

    bool InitMediaEngine() {
        if (FAILED(MFCreateDXGIDeviceManager(&m_resetToken, &m_dxgiMgr)) || !m_dxgiMgr) {
            return false;
        }
        if (FAILED(m_dxgiMgr->ResetDevice(m_device, m_resetToken))) {
            return false;
        }

        IMFAttributes* attrs = nullptr;
        if (FAILED(MFCreateAttributes(&attrs, 4)) || !attrs) return false;

        m_notify = new MediaEngineNotify(m_eventHwnd, m_eventMsg);
        attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, static_cast<IMFMediaEngineNotify*>(m_notify));
        attrs->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, m_dxgiMgr);
        attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);

        IMFMediaEngineClassFactory* factory = nullptr;
        HRESULT hr = CoCreateInstance(
            CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_IMFMediaEngineClassFactory, reinterpret_cast<void**>(&factory));
        if (SUCCEEDED(hr) && factory) {
            hr = factory->CreateInstance(MF_MEDIA_ENGINE_FORCEMUTE, attrs, &m_engine);
            factory->Release();
        }
        attrs->Release();
        return SUCCEEDED(hr) && m_engine != nullptr;
    }

    bool RenderFrameNow() {
        if (!m_engine || !m_swapChain) return false;
        if (m_vidW == 0 || m_vidH == 0) {
            RefreshVideoSize();
        }

        ID3D11Texture2D* backBuffer = nullptr;
        if (FAILED(m_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuffer))) || !backBuffer) {
            return false;
        }

        const MFVideoNormalizedRect srcNorm = ComputeCoverSourceRect(m_vidW, m_vidH, m_width, m_height);
        const RECT dstRc{ 0, 0, m_width, m_height };
        const MFARGB bg{ 0, 0, 0, 255 };
        const HRESULT hr = m_engine->TransferVideoFrame(backBuffer, &srcNorm, &dstRc, &bg);
        backBuffer->Release();

        if (SUCCEEDED(hr)) {
            m_swapChain->Present(0, 0);
            m_hasFirstFrame = true;
            return true;
        }
        return false;
    }

    HWND m_hostHwnd = nullptr;
    HWND m_eventHwnd = nullptr;
    UINT m_eventMsg = 0;
    int  m_width = 1920;
    int  m_height = 1080;

    bool m_mfStarted = false;
    bool m_ready = false;
    bool m_hasFirstFrame = false;
    bool m_paused = false;
    uint32_t m_vidW = 0;
    uint32_t m_vidH = 0;
    std::wstring m_currentPath;

    UINT m_resetToken = 0;
    ID3D11Device*          m_device = nullptr;
    ID3D11DeviceContext*   m_ctx = nullptr;
    IDXGISwapChain1*       m_swapChain = nullptr;
    IMFDXGIDeviceManager*  m_dxgiMgr = nullptr;
    MediaEngineNotify*     m_notify = nullptr;
    IMFMediaEngine*        m_engine = nullptr;
};

} // namespace akwall
