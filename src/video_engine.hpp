#pragma once

#include "akw_codec.hpp"
#include "akw_crypto.hpp"
#include "akw_format.hpp"
#include "shaders_dxbc.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>

namespace akwall {

struct CoverUvRect {
    float left   = 0.0f;
    float top    = 0.0f;
    float right  = 1.0f;
    float bottom = 1.0f;
};

// Computes centered aspect-fill normalized source crop rect in [0..1]
// so any video aspect ratio fills the target display without stretching.
inline CoverUvRect ComputeCoverSourceRect(uint32_t vidW, uint32_t vidH, int outW, int outH) noexcept {
    CoverUvRect rc{ 0.0f, 0.0f, 1.0f, 1.0f };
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

class VideoWallpaperEngine {
public:
    bool Init(HWND hostHwnd, int width, int height) {
        m_hostHwnd = hostHwnd;
        m_width = std::max(width, 1);
        m_height = std::max(height, 1);

        QueryPerformanceFrequency(&m_qpcFreq);
        QueryPerformanceCounter(&m_lastTick);

        if (!m_decomp.IsValid()) return false;
        return InitD3D11Pipeline();
    }

    ~VideoWallpaperEngine() {
        Shutdown();
    }

    void Shutdown() {
        CloseActiveFile();
        ReleaseVideoTextures();
        ReleaseRenderTarget();

        if (m_sampler)    { m_sampler->Release(); m_sampler = nullptr; }
        if (m_cbUv)       { m_cbUv->Release(); m_cbUv = nullptr; }
        if (m_ps)         { m_ps->Release(); m_ps = nullptr; }
        if (m_vs)         { m_vs->Release(); m_vs = nullptr; }
        if (m_swapChain)  { m_swapChain->Release(); m_swapChain = nullptr; }
        if (m_ctx)        { m_ctx->Release(); m_ctx = nullptr; }
        if (m_device)     { m_device->Release(); m_device = nullptr; }

        m_ready = false;
        m_hasFirstFrame = false;
    }

    bool Resize(int width, int height) {
        if (!m_swapChain || width <= 0 || height <= 0) return false;
        if (width == m_width && height == m_height) return true;
        m_width = width;
        m_height = height;

        ReleaseRenderTarget();
        if (FAILED(m_swapChain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0))) {
            return false;
        }
        if (!RefreshBackBufferRtv()) return false;

        m_uvDirty = true;
        if (m_ready && m_hasFirstFrame) {
            return DrawAndPresentCurrentFrame();
        }
        return true;
    }

    bool LoadVideo(const std::wstring& path) {
        if (!m_device || !m_swapChain || path.empty()) return false;

        CloseActiveFile();
        m_currentPath = path;
        m_ready = false;
        m_hasFirstFrame = false;

        HANDLE hFile = CreateFileW(
            path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) return false;

        LARGE_INTEGER fileSize{};
        if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < static_cast<LONGLONG>(sizeof(AkwHeader))) {
            CloseHandle(hFile);
            return false;
        }

        AkwHeader hdr{};
        DWORD bytesRead = 0;
        if (!ReadFile(hFile, &hdr, sizeof(hdr), &bytesRead, nullptr) || bytesRead != sizeof(hdr) || !ValidateAkwHeader(hdr)) {
            CloseHandle(hFile);
            return false;
        }

        std::vector<uint8_t> dpapiBlob;
        if (hdr.dpapiBlobSize > 0) {
            dpapiBlob.resize(hdr.dpapiBlobSize);
            if (!ReadFile(hFile, dpapiBlob.data(), hdr.dpapiBlobSize, &bytesRead, nullptr) || bytesRead != hdr.dpapiBlobSize) {
                CloseHandle(hFile);
                return false;
            }
        }

        std::array<uint8_t, 32> streamKey{}, macKey{};
        if (hdr.flags & kAkwFlagMachineKey) {
            if (!UnprotectKeyDpapi(dpapiBlob.data(), dpapiBlob.size(), streamKey.data())) {
                CloseHandle(hFile);
                return false;
            }
            static constexpr char kDpapiMacCtx[] = "AKW1-DPAPI-MAC";
            HmacSha256(streamKey.data(), streamKey.size(),
                reinterpret_cast<const uint8_t*>(kDpapiMacCtx), sizeof(kDpapiMacCtx) - 1, macKey);
        } else {
            if (!DeriveFileStreamKey(hdr.fileNonce, streamKey, macKey)) {
                CloseHandle(hFile);
                return false;
            }
        }

        const uint64_t tableBytes = static_cast<uint64_t>(hdr.frameCount) * sizeof(AkwFrameEntry);
        if (hdr.frameTableOffset + tableBytes > static_cast<uint64_t>(fileSize.QuadPart)) {
            SecureZeroMemory(streamKey.data(), streamKey.size());
            SecureZeroMemory(macKey.data(), macKey.size());
            CloseHandle(hFile);
            return false;
        }

        std::vector<AkwFrameEntry> entries(hdr.frameCount);
        LARGE_INTEGER seekPos{};
        seekPos.QuadPart = static_cast<LONGLONG>(hdr.frameTableOffset);
        if (!SetFilePointerEx(hFile, seekPos, nullptr, FILE_BEGIN) ||
            !ReadFile(hFile, entries.data(), static_cast<DWORD>(tableBytes), &bytesRead, nullptr) ||
            bytesRead != tableBytes) {
            SecureZeroMemory(streamKey.data(), streamKey.size());
            SecureZeroMemory(macKey.data(), macKey.size());
            CloseHandle(hFile);
            return false;
        }

        const auto macPayload = BuildAkwMacPayload(hdr, dpapiBlob, entries);
        std::array<uint8_t, 32> computedMac{};
        const bool macOk = HmacSha256(macKey.data(), macKey.size(), macPayload.data(), macPayload.size(), computedMac) &&
                           ConstantTimeEqual(computedMac.data(), hdr.macTag, 32);
        SecureZeroMemory(macKey.data(), macKey.size());
        if (!macOk) {
            SecureZeroMemory(streamKey.data(), streamKey.size());
            CloseHandle(hFile);
            return false;
        }

        // Validate frame offset table bounds once upfront.
        uint32_t maxEnc = 0, maxRaw = 0;
        for (const auto& fe : entries) {
            if (fe.encryptedSize == 0 || fe.rawPacketSize == 0 ||
                fe.offset + fe.encryptedSize > hdr.frameTableOffset) {
                SecureZeroMemory(streamKey.data(), streamKey.size());
                CloseHandle(hFile);
                return false;
            }
            if (fe.encryptedSize > maxEnc) maxEnc = fe.encryptedSize;
            if (fe.rawPacketSize > maxRaw) maxRaw = fe.rawPacketSize;
        }

        if (!EnsureFrameBuffersAndTextures(hdr.width, hdr.height, hdr.codedWidth, hdr.codedHeight)) {
            SecureZeroMemory(streamKey.data(), streamKey.size());
            CloseHandle(hFile);
            return false;
        }

        m_file = hFile;
        m_hdr = hdr;
        m_streamKey = streamKey;
        m_entries = std::move(entries);
        m_encBuf.resize(maxEnc);
        m_rawBuf.resize(maxRaw);
        m_nextFrame = 0;
        m_uvDirty = true;
        m_accumSec = 0.0;
        m_nativeStepSec = static_cast<double>(m_hdr.fpsDen) / static_cast<double>(m_hdr.fpsNum);
        m_ready = true;

        // Immediately decode and show Frame 0 even if initially paused.
        if (!DecodeSingleFrame(0, true)) {
            CloseActiveFile();
            m_ready = false;
            return false;
        }
        m_nextFrame = (m_hdr.frameCount > 1) ? 1 : 0;
        QueryPerformanceCounter(&m_lastTick);
        if (m_paused) {
            TrimWorkingSet();
        }
        return true;
    }

    void SetTargetFps(int fps) noexcept {
        m_targetFps = (fps >= 45) ? 60 : 30;
    }

    void SetPaused(bool paused) {
        if (m_paused == paused) return;
        m_paused = paused;
        if (!m_ready) return;

        if (paused) {
            TrimWorkingSet();
        } else {
            QueryPerformanceCounter(&m_lastTick);
            m_accumSec = m_nativeStepSec;
            TickAndRender();
        }
    }

    // Advances stream timing and renders at most once per timer tick.
    bool TickAndRender() {
        if (!m_ready || m_paused || m_hdr.frameCount <= 1) return false;

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        double dt = static_cast<double>(now.QuadPart - m_lastTick.QuadPart) / static_cast<double>(m_qpcFreq.QuadPart);
        m_lastTick = now;
        dt = std::clamp(dt, 0.0, 0.1);
        m_accumSec += dt;

        const double nativeFps = static_cast<double>(m_hdr.fpsNum) / static_cast<double>(m_hdr.fpsDen);
        const double minPresentInterval = (nativeFps > 45.0 && m_targetFps <= 30) ? (1.0 / 30.0) : m_nativeStepSec;
        if (m_accumSec + 0.001 < minPresentInterval) {
            return false;
        }

        int decoded = 0;
        uint32_t lastDecodedIdx = m_nextFrame;
        while (m_accumSec + 0.001 >= m_nativeStepSec && decoded < 4) {
            m_accumSec -= m_nativeStepSec;
            lastDecodedIdx = m_nextFrame;
            if (!DecodeSingleFrame(lastDecodedIdx, false)) {
                return false;
            }
            m_nextFrame = (m_nextFrame + 1) % m_hdr.frameCount;
            ++decoded;
        }
        if (m_accumSec > m_nativeStepSec) m_accumSec = 0.0;

        if (decoded > 0) {
            return UploadAndPresentRec();
        }
        return false;
    }

    bool IsPaused() const noexcept { return m_paused; }
    bool IsReady() const noexcept { return m_ready; }
    bool HasFirstFrame() const noexcept { return m_hasFirstFrame; }
    uint32_t VideoWidth() const noexcept { return m_hdr.width; }
    uint32_t VideoHeight() const noexcept { return m_hdr.height; }
    const std::wstring& CurrentPath() const noexcept { return m_currentPath; }

private:
    static void TrimWorkingSet() noexcept {
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    }

    void CloseActiveFile() noexcept {
        if (m_file != INVALID_HANDLE_VALUE) {
            CloseHandle(m_file);
            m_file = INVALID_HANDLE_VALUE;
        }
        SecureZeroMemory(m_streamKey.data(), m_streamKey.size());
        m_entries.clear();
        m_hdr = AkwHeader{};
    }

    void ReleaseRenderTarget() noexcept {
        if (m_rtv) { m_rtv->Release(); m_rtv = nullptr; }
    }

    void ReleaseVideoTextures() noexcept {
        if (m_ySrv)  { m_ySrv->Release();  m_ySrv = nullptr; }
        if (m_uvSrv) { m_uvSrv->Release(); m_uvSrv = nullptr; }
        if (m_yTex)  { m_yTex->Release();  m_yTex = nullptr; }
        if (m_uvTex) { m_uvTex->Release(); m_uvTex = nullptr; }
        m_texW = 0;
        m_texH = 0;
    }

    bool RefreshBackBufferRtv() {
        if (!m_swapChain || !m_device) return false;
        ID3D11Texture2D* bb = nullptr;
        if (FAILED(m_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) || !bb) {
            return false;
        }
        const HRESULT hr = m_device->CreateRenderTargetView(bb, nullptr, &m_rtv);
        bb->Release();
        return SUCCEEDED(hr) && m_rtv != nullptr;
    }

    bool InitD3D11Pipeline() {
        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
        };
        // No VIDEO_SUPPORT and no D3DCompile: minimal D3D11 surface + precompiled DXBC shaders.
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            &m_device, nullptr, &m_ctx);
        if (FAILED(hr) || !m_device) return false;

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
        sd.Width = static_cast<UINT>(m_width);
        sd.Height = static_cast<UINT>(m_height);
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

        hr = factory->CreateSwapChainForHwnd(m_device, m_hostHwnd, &sd, nullptr, nullptr, &m_swapChain);
        factory->Release();
        if (FAILED(hr) || !m_swapChain || !RefreshBackBufferRtv()) return false;

        if (FAILED(m_device->CreateVertexShader(kFullscreenVsDxbc, sizeof(kFullscreenVsDxbc), nullptr, &m_vs)) ||
            FAILED(m_device->CreatePixelShader(kNv12CoverPsDxbc, sizeof(kNv12CoverPsDxbc), nullptr, &m_ps))) {
            return false;
        }

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 16;
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_cbUv))) return false;

        D3D11_SAMPLER_DESC smp{};
        smp.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(m_device->CreateSamplerState(&smp, &m_sampler))) return false;

        const float initCol[4] = { 0.04f, 0.05f, 0.07f, 1.0f };
        m_ctx->ClearRenderTargetView(m_rtv, initCol);
        m_swapChain->Present(0, 0);
        return true;
    }

    bool EnsureFrameBuffersAndTextures(uint16_t w, uint16_t h, uint16_t codedW, uint16_t codedH) {
        const size_t ySz = static_cast<size_t>(codedW) * codedH;
        const size_t uvSz = static_cast<size_t>(codedW) * (codedH / 2);
        m_refY.assign(ySz, 16);
        m_recY.assign(ySz, 16);
        m_refUV.assign(uvSz, 128);
        m_recUV.assign(uvSz, 128);

        if (m_texW == w && m_texH == h && m_yTex && m_uvTex) {
            return true;
        }
        ReleaseVideoTextures();

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_yTex))) return false;

        td.Width = w / 2;
        td.Height = h / 2;
        td.Format = DXGI_FORMAT_R8G8_UNORM;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_uvTex))) {
            ReleaseVideoTextures();
            return false;
        }

        if (FAILED(m_device->CreateShaderResourceView(m_yTex, nullptr, &m_ySrv)) ||
            FAILED(m_device->CreateShaderResourceView(m_uvTex, nullptr, &m_uvSrv))) {
            ReleaseVideoTextures();
            return false;
        }

        m_texW = w;
        m_texH = h;
        return true;
    }

    bool DecodeSingleFrame(uint32_t frameIdx, bool uploadNow) {
        if (frameIdx >= m_entries.size() || m_file == INVALID_HANDLE_VALUE) return false;
        const AkwFrameEntry& fe = m_entries[frameIdx];

        if (frameIdx == 0 || m_curFilePos != fe.offset) {
            LARGE_INTEGER pos{};
            pos.QuadPart = static_cast<LONGLONG>(fe.offset);
            if (!SetFilePointerEx(m_file, pos, nullptr, FILE_BEGIN)) return false;
            m_curFilePos = fe.offset;
        }

        DWORD readBytes = 0;
        if (!ReadFile(m_file, m_encBuf.data(), fe.encryptedSize, &readBytes, nullptr) || readBytes != fe.encryptedSize) {
            return false;
        }
        m_curFilePos += fe.encryptedSize;

        const auto nonce = MakeFrameNonce(m_hdr.fileNonce, frameIdx);
        ChaCha20Xor(m_streamKey.data(), 1, nonce.data(), m_encBuf.data(), fe.encryptedSize);

        if (!m_decomp.DecompressExact(m_encBuf.data(), fe.encryptedSize, fe.rawPacketSize, m_rawBuf)) {
            return false;
        }

        const bool isKf = (fe.flags & kAkwFrameKeyframe) != 0;
        // Double buffer: decode into m_rec using m_ref, then swap so m_ref always holds the newest decoded frame.
        if (!DecodeAkwFrame(
                m_rawBuf.data(), fe.rawPacketSize,
                m_refY.data(), m_refUV.data(),
                m_recY.data(), m_recUV.data(),
                m_hdr.codedWidth, m_hdr.codedHeight, isKf)) {
            return false;
        }

        m_refY.swap(m_recY);
        m_refUV.swap(m_recUV);

        if (uploadNow) {
            return UploadAndPresentRec();
        }
        return true;
    }

    bool UploadAndPresentRec() {
        if (!m_yTex || !m_uvTex || !m_ctx) return false;

        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(m_ctx->Map(m_yTex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            uint8_t* dst = static_cast<uint8_t*>(ms.pData);
            for (UINT r = 0; r < m_hdr.height; ++r) {
                std::memcpy(dst + r * ms.RowPitch, m_refY.data() + r * m_hdr.codedWidth, m_hdr.width);
            }
            m_ctx->Unmap(m_yTex, 0);
        }

        if (SUCCEEDED(m_ctx->Map(m_uvTex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            uint8_t* dst = static_cast<uint8_t*>(ms.pData);
            for (UINT r = 0; r < m_hdr.height / 2u; ++r) {
                std::memcpy(dst + r * ms.RowPitch, m_refUV.data() + r * m_hdr.codedWidth, m_hdr.width);
            }
            m_ctx->Unmap(m_uvTex, 0);
        }

        return DrawAndPresentCurrentFrame();
    }

    bool DrawAndPresentCurrentFrame() {
        if (!m_ctx || !m_rtv || !m_swapChain || !m_ySrv || !m_uvSrv) return false;

        if (m_uvDirty) {
            const CoverUvRect uv = ComputeCoverSourceRect(m_hdr.width, m_hdr.height, m_width, m_height);
            m_ctx->UpdateSubresource(m_cbUv, 0, nullptr, &uv, 0, 0);
            m_uvDirty = false;
        }

        m_ctx->OMSetRenderTargets(1, &m_rtv, nullptr);
        const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
        m_ctx->RSSetViewports(1, &vp);
        m_ctx->VSSetShader(m_vs, nullptr, 0);
        m_ctx->VSSetConstantBuffers(0, 1, &m_cbUv);
        m_ctx->PSSetShader(m_ps, nullptr, 0);
        ID3D11ShaderResourceView* srvs[2] = { m_ySrv, m_uvSrv };
        m_ctx->PSSetShaderResources(0, 2, srvs);
        m_ctx->PSSetSamplers(0, 1, &m_sampler);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->Draw(3, 0);

        m_swapChain->Present(0, 0);
        m_hasFirstFrame = true;
        return true;
    }

    HWND m_hostHwnd = nullptr;
    int  m_width = 1920;
    int  m_height = 1080;
    int  m_targetFps = 30;

    bool m_ready = false;
    bool m_hasFirstFrame = false;
    bool m_paused = false;
    bool m_uvDirty = true;
    std::wstring m_currentPath;

    HANDLE m_file = INVALID_HANDLE_VALUE;
    uint64_t m_curFilePos = 0;
    AkwHeader m_hdr{};
    std::array<uint8_t, 32> m_streamKey{};
    std::vector<AkwFrameEntry> m_entries;
    std::vector<uint8_t> m_encBuf;
    std::vector<uint8_t> m_rawBuf;
    std::vector<uint8_t> m_refY;
    std::vector<uint8_t> m_refUV;
    std::vector<uint8_t> m_recY;
    std::vector<uint8_t> m_recUV;
    AkwDecompressor m_decomp;

    uint32_t m_nextFrame = 0;
    double m_nativeStepSec = 1.0 / 30.0;
    double m_accumSec = 0.0;
    LARGE_INTEGER m_qpcFreq{};
    LARGE_INTEGER m_lastTick{};

    ID3D11Device*             m_device = nullptr;
    ID3D11DeviceContext*      m_ctx = nullptr;
    IDXGISwapChain1*          m_swapChain = nullptr;
    ID3D11RenderTargetView*   m_rtv = nullptr;
    ID3D11VertexShader*       m_vs = nullptr;
    ID3D11PixelShader*        m_ps = nullptr;
    ID3D11Buffer*             m_cbUv = nullptr;
    ID3D11SamplerState*       m_sampler = nullptr;
    ID3D11Texture2D*          m_yTex = nullptr;
    ID3D11Texture2D*          m_uvTex = nullptr;
    ID3D11ShaderResourceView* m_ySrv = nullptr;
    ID3D11ShaderResourceView* m_uvSrv = nullptr;
    uint16_t                  m_texW = 0;
    uint16_t                  m_texH = 0;
};

} // namespace akwall
