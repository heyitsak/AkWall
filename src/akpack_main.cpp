#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "akw_codec.hpp"
#include "akw_crypto.hpp"
#include "akw_format.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>

using Microsoft::WRL::ComPtr;

namespace {

std::wstring MakeDefaultAkwPath(const std::wstring& inputPath) {
    const size_t dot = inputPath.find_last_of(L'.');
    const size_t slash = inputPath.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        return inputPath.substr(0, dot) + L".akw";
    }
    return inputPath + L".akw";
}

bool PackVideoToAkw(
    const std::wstring& inputPath,
    const std::wstring& outputPath,
    int qualityQ,
    int targetFpsCap,
    uint32_t keyframeInterval,
    bool machineLock) {
    ComPtr<IMFAttributes> attrs;
    if (FAILED(MFCreateAttributes(&attrs, 1))) return false;
    attrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, FALSE);

    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(inputPath.c_str(), attrs.Get(), &reader);
    if (FAILED(hr) || !reader) {
        std::fwprintf(stderr, L"Failed to open input: %ls (0x%08lX)\n", inputPath.c_str(), hr);
        return false;
    }

    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    ComPtr<IMFMediaType> nativeType;
    UINT32 fpsNum = 30, fpsDen = 1;
    if (SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nativeType))) {
        MFGetAttributeRatio(nativeType.Get(), MF_MT_FRAME_RATE, &fpsNum, &fpsDen);
        if (fpsNum == 0 || fpsDen == 0) { fpsNum = 30; fpsDen = 1; }
    }

    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, outType.Get());
    if (FAILED(hr)) {
        std::fwprintf(stderr, L"Failed to configure NV12 decoder output: 0x%08lX\n", hr);
        return false;
    }

    ComPtr<IMFMediaType> curType;
    reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &curType);
    UINT32 vidW = 0, vidH = 0;
    MFGetAttributeSize(curType.Get(), MF_MT_FRAME_SIZE, &vidW, &vidH);
    if (vidW == 0 || vidH == 0 || vidW > 7680 || vidH > 4320) {
        std::fwprintf(stderr, L"Unsupported resolution %ux%u\n", vidW, vidH);
        return false;
    }
    UINT32 defStride = vidW;
    curType->GetUINT32(MF_MT_DEFAULT_STRIDE, &defStride);
    const uint32_t absStride = static_cast<uint32_t>(std::abs(static_cast<int32_t>(defStride)));
    const uint32_t srcStride = std::max(vidW, absStride);

    const uint16_t outW = static_cast<uint16_t>(vidW & ~1u);
    const uint16_t outH = static_cast<uint16_t>(vidH & ~1u);
    const uint16_t codedW = akwall::Align16(outW);
    const uint16_t codedH = akwall::Align16(outH);

    double srcFps = static_cast<double>(fpsNum) / static_cast<double>(fpsDen);
    uint32_t outFpsNum = fpsNum, outFpsDen = fpsDen;
    double stepSec = 0.0;
    if (targetFpsCap > 0 && srcFps > targetFpsCap + 0.5) {
        outFpsNum = static_cast<uint32_t>(targetFpsCap);
        outFpsDen = 1;
        stepSec = 1.0 / static_cast<double>(targetFpsCap);
    }

    akwall::AkwCompressor comp;
    if (!comp.IsValid()) {
        std::fwprintf(stderr, L"Failed to initialize XPRESS_HUFF compressor\n");
        return false;
    }

    akwall::AkwHeader hdr{};
    hdr.magic = akwall::kAkwMagic;
    hdr.version = akwall::kAkwVersion;
    hdr.codecId = akwall::kAkwCodecWhtMotion;
    hdr.flags = machineLock ? akwall::kAkwFlagMachineKey : 0;
    hdr.width = outW;
    hdr.height = outH;
    hdr.codedWidth = codedW;
    hdr.codedHeight = codedH;
    hdr.fpsNum = outFpsNum;
    hdr.fpsDen = outFpsDen;
    hdr.keyframeInterval = std::max<uint32_t>(1, keyframeInterval);

    if (!akwall::RandomBytes(hdr.fileNonce, sizeof(hdr.fileNonce))) {
        std::fwprintf(stderr, L"CSPRNG failure\n");
        return false;
    }

    std::array<uint8_t, 32> streamKey{}, macKey{};
    std::vector<uint8_t> dpapiBlob;
    if (machineLock) {
        if (!akwall::RandomBytes(streamKey.data(), streamKey.size()) ||
            !akwall::ProtectKeyDpapi(streamKey.data(), dpapiBlob)) {
            std::fwprintf(stderr, L"DPAPI protection failure\n");
            return false;
        }
        static constexpr char kDpapiMacCtx[] = "AKW1-DPAPI-MAC";
        akwall::HmacSha256(streamKey.data(), streamKey.size(),
            reinterpret_cast<const uint8_t*>(kDpapiMacCtx), sizeof(kDpapiMacCtx) - 1, macKey);
        hdr.dpapiBlobSize = static_cast<uint16_t>(dpapiBlob.size());
    } else {
        if (!akwall::DeriveFileStreamKey(hdr.fileNonce, streamKey, macKey)) {
            std::fwprintf(stderr, L"Key derivation failure\n");
            return false;
        }
    }

    const std::wstring tmpPath = outputPath + L".tmp";
    HANDLE hOut = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) {
        std::fwprintf(stderr, L"Failed to create %ls\n", tmpPath.c_str());
        return false;
    }

    auto writeAll = [&](const void* data, size_t len) -> bool {
        const uint8_t* ptr = static_cast<const uint8_t*>(data);
        size_t rem = len;
        while (rem > 0) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(rem, 16u * 1024u * 1024u));
            DWORD written = 0;
            if (!WriteFile(hOut, ptr, chunk, &written, nullptr) || written != chunk) return false;
            ptr += chunk;
            rem -= chunk;
        }
        return true;
    };

    // Reserve header + optional DPAPI blob
    std::vector<uint8_t> zeros(sizeof(akwall::AkwHeader) + dpapiBlob.size(), 0);
    if (!writeAll(zeros.data(), zeros.size())) {
        CloseHandle(hOut);
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    uint64_t curOffset = zeros.size();
    const size_t yPlaneSz = static_cast<size_t>(codedW) * codedH;
    const size_t uvPlaneSz = static_cast<size_t>(codedW) * (codedH / 2);

    std::vector<uint8_t> srcY(yPlaneSz, 16), srcUV(uvPlaneSz, 128);
    std::vector<uint8_t> refY(yPlaneSz, 16), refUV(uvPlaneSz, 128);
    std::vector<uint8_t> recY(yPlaneSz, 16), recUV(uvPlaneSz, 128);
    akwall::AkwEncoderScratch ws;
    std::vector<uint8_t> rawPkt, compPkt;
    std::vector<akwall::AkwFrameEntry> entries;

    double nextKeepSec = -1.0;
    uint32_t outFrameIdx = 0;
    const auto tStart = std::chrono::steady_clock::now();

    for (;;) {
        DWORD streamIdx = 0, flags = 0;
        LONGLONG tsHns = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIdx, &flags, &tsHns, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) break;
        if (!sample) continue;

        const double ptsSec = static_cast<double>(tsHns) / 10000000.0;
        if (stepSec > 0.0 && nextKeepSec >= 0.0 && ptsSec + 0.002 < nextKeepSec) {
            continue;
        }
        if (stepSec > 0.0) {
            nextKeepSec = (nextKeepSec < 0.0) ? (ptsSec + stepSec) : (nextKeepSec + stepSec);
        }

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) continue;
        BYTE* ptr = nullptr;
        DWORD curLen = 0;
        if (FAILED(buf->Lock(&ptr, nullptr, &curLen)) || !ptr) continue;

        const uint32_t planeRows = (curLen >= srcStride * codedH * 3u / 2u && vidH < codedH) ? codedH : vidH;
        if (curLen >= srcStride * (planeRows + outH / 2)) {
            for (uint16_t r = 0; r < outH; ++r) {
                std::memcpy(srcY.data() + r * codedW, ptr + r * srcStride, outW);
                if (codedW > outW) std::memset(srcY.data() + r * codedW + outW, srcY[r * codedW + outW - 1], codedW - outW);
            }
            for (uint16_t r = outH; r < codedH; ++r) {
                std::memcpy(srcY.data() + r * codedW, srcY.data() + (outH - 1) * codedW, codedW);
            }
            const uint8_t* uvBase = ptr + static_cast<size_t>(srcStride) * planeRows;
            for (uint16_t r = 0; r < outH / 2; ++r) {
                std::memcpy(srcUV.data() + r * codedW, uvBase + r * srcStride, outW);
                if (codedW > outW) {
                    const uint8_t lu = srcUV[r * codedW + outW - 2], lv = srcUV[r * codedW + outW - 1];
                    for (uint16_t c = outW; c < codedW; c += 2) {
                        srcUV[r * codedW + c] = lu;
                        srcUV[r * codedW + c + 1] = lv;
                    }
                }
            }
            for (uint16_t r = outH / 2; r < codedH / 2; ++r) {
                std::memcpy(srcUV.data() + r * codedW, srcUV.data() + (outH / 2 - 1) * codedW, codedW);
            }

            const bool isKf = (outFrameIdx % hdr.keyframeInterval) == 0;
            if (!akwall::EncodeAkwFrame(srcY.data(), srcUV.data(), refY.data(), refUV.data(),
                    recY.data(), recUV.data(), codedW, codedH, qualityQ, isKf, ws, rawPkt) ||
                !comp.CompressBuffer(rawPkt.data(), rawPkt.size(), compPkt)) {
                buf->Unlock();
                CloseHandle(hOut);
                DeleteFileW(tmpPath.c_str());
                return false;
            }

            const auto nonce = akwall::MakeFrameNonce(hdr.fileNonce, outFrameIdx);
            akwall::ChaCha20Xor(streamKey.data(), 1, nonce.data(), compPkt.data(), compPkt.size());

            if (!writeAll(compPkt.data(), compPkt.size())) {
                buf->Unlock();
                CloseHandle(hOut);
                DeleteFileW(tmpPath.c_str());
                return false;
            }

            akwall::AkwFrameEntry fe{};
            fe.offset = curOffset;
            fe.encryptedSize = static_cast<uint32_t>(compPkt.size());
            fe.rawPacketSize = static_cast<uint32_t>(rawPkt.size());
            fe.flags = isKf ? akwall::kAkwFrameKeyframe : 0u;
            entries.push_back(fe);

            curOffset += compPkt.size();
            refY.swap(recY);
            refUV.swap(recUV);
            ++outFrameIdx;

            if (outFrameIdx % 120 == 0) {
                std::wprintf(L"\rPacking %ls: %u frames (%.1f MB)...", outputPath.c_str(), outFrameIdx, curOffset / (1024.0 * 1024.0));
                std::fflush(stdout);
            }
        }
        buf->Unlock();
    }

    if (entries.empty()) {
        CloseHandle(hOut);
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    hdr.frameCount = static_cast<uint32_t>(entries.size());
    hdr.frameTableOffset = curOffset;
    if (!writeAll(entries.data(), entries.size() * sizeof(akwall::AkwFrameEntry))) {
        CloseHandle(hOut);
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    const auto macPayload = akwall::BuildAkwMacPayload(hdr, dpapiBlob, entries);
    std::array<uint8_t, 32> mac{};
    if (!akwall::HmacSha256(macKey.data(), macKey.size(), macPayload.data(), macPayload.size(), mac)) {
        CloseHandle(hOut);
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    std::memcpy(hdr.macTag, mac.data(), 32);

    LARGE_INTEGER zeroPos{};
    if (!SetFilePointerEx(hOut, zeroPos, nullptr, FILE_BEGIN) ||
        !writeAll(&hdr, sizeof(hdr)) ||
        (!dpapiBlob.empty() && !writeAll(dpapiBlob.data(), dpapiBlob.size()))) {
        CloseHandle(hOut);
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    CloseHandle(hOut);
    SecureZeroMemory(streamKey.data(), streamKey.size());
    SecureZeroMemory(macKey.data(), macKey.size());

    if (!MoveFileExW(tmpPath.c_str(), outputPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count();
    const double mb = (curOffset + entries.size() * sizeof(akwall::AkwFrameEntry)) / (1024.0 * 1024.0);
    std::wprintf(L"\nPacked %ls: %ux%u @ %.2f fps, %u frames, %.2f MB in %.1fs\n",
        outputPath.c_str(), outW, outH, static_cast<double>(outFpsNum) / outFpsDen, hdr.frameCount, mb, sec);
    return true;
}

bool IsMp4Like(const wchar_t* name) {
    const std::wstring s = name;
    const size_t dot = s.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = s.substr(dot);
    for (wchar_t& c : ext) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + 32);
    return ext == L".mp4" || ext == L".mkv" || ext == L".webm" || ext == L".mov" || ext == L".m4v";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::wprintf(L"Usage:\n  AkPack.exe <input.mp4> [output.akw] [--q 12] [--fps 30|60] [--kf 90] [--machine-lock]\n  AkPack.exe --pack-dir <folder> [--q 12] [--fps 30|60] [--kf 90] [--machine-lock]\n");
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);

    int qualityQ = 12;
    int fpsCap = 0;
    uint32_t kfInterval = 90;
    bool machineLock = false;
    bool packDir = false;
    std::wstring arg1, arg2;

    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--q" && i + 1 < argc) qualityQ = std::clamp(_wtoi(argv[++i]), 4, 48);
        else if (a == L"--fps" && i + 1 < argc) fpsCap = std::max(0, _wtoi(argv[++i]));
        else if (a == L"--kf" && i + 1 < argc) kfInterval = static_cast<uint32_t>(std::max(1, _wtoi(argv[++i])));
        else if (a == L"--machine-lock") machineLock = true;
        else if (a == L"--pack-dir") packDir = true;
        else if (arg1.empty()) arg1 = a;
        else if (arg2.empty()) arg2 = a;
    }

    int exitCode = 0;
    if (packDir) {
        if (arg1.empty()) { exitCode = 1; }
        else {
            std::wstring dir = arg1;
            if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && IsMp4Like(fd.cFileName)) {
                        const std::wstring inFile = dir + fd.cFileName;
                        const std::wstring outFile = MakeDefaultAkwPath(inFile);
                        if (!PackVideoToAkw(inFile, outFile, qualityQ, fpsCap, kfInterval, machineLock)) {
                            exitCode = 1;
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
    } else {
        const std::wstring outFile = arg2.empty() ? MakeDefaultAkwPath(arg1) : arg2;
        if (!PackVideoToAkw(arg1, outFile, qualityQ, fpsCap, kfInterval, machineLock)) {
            exitCode = 1;
        }
    }

    MFShutdown();
    CoUninitialize();
    return exitCode;
}
