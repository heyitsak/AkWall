#include "../src/akw_codec.hpp"
#include "../src/akw_crypto.hpp"
#include "../src/akw_format.hpp"
#include "../src/config.hpp"
#include "../src/video_engine.hpp"
#include "../src/visibility_probe.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static bool Approx(float a, float b, float eps = 0.002f) {
    return std::fabs(a - b) <= eps;
}

static void TestCoverCropMath() {
    auto exact = akwall::ComputeCoverSourceRect(1920, 1080, 1920, 1080);
    assert(Approx(exact.left, 0.0f) && Approx(exact.top, 0.0f));
    assert(Approx(exact.right, 1.0f) && Approx(exact.bottom, 1.0f));

    auto wide = akwall::ComputeCoverSourceRect(2560, 1080, 1920, 1080);
    assert(Approx(wide.left, 0.125f) && Approx(wide.right, 0.875f));
    assert(Approx(wide.top, 0.0f) && Approx(wide.bottom, 1.0f));

    auto tall = akwall::ComputeCoverSourceRect(1080, 1920, 1920, 1080);
    assert(Approx(tall.left, 0.0f) && Approx(tall.right, 1.0f));
    assert(tall.top > 0.3f && tall.bottom < 0.7f);

    auto bad = akwall::ComputeCoverSourceRect(0, 0, 1920, 1080);
    assert(Approx(bad.left, 0.0f) && Approx(bad.right, 1.0f));
}

static void TestVisibilityAndPauseRules() {
    assert(akwall::ShouldPausePlayback(false, true, false, false, false, false) == false);
    assert(akwall::ShouldPausePlayback(true,  false, false, false, false, false) == true);
    assert(akwall::ShouldPausePlayback(false, false, false, false, false, true)  == true);
    assert(akwall::ShouldPausePlayback(false, true, true, false, false, false)   == true);
    assert(akwall::ShouldPausePlayback(false, false, true, false, false, false)  == false);
    assert(akwall::ShouldPausePlayback(false, true, false, true, true, false)    == true);
    assert(akwall::ShouldPausePlayback(false, true, false, false, true, false)   == false);

    const RECT mon{ 0, 0, 1920, 1080 };
    const RECT full{ 0, 0, 1920, 1080 };
    const RECT nearFull{ -8, -8, 1928, 1088 };
    const RECT halfScreen{ 0, 0, 960, 1080 };
    assert(akwall::RectCoversMonitor(full, mon) == true);
    assert(akwall::RectCoversMonitor(nearFull, mon) == true);
    assert(akwall::RectCoversMonitor(halfScreen, mon) == false);

    assert(akwall::IsShellOrDesktopWindow(L"Progman") == true);
    assert(akwall::IsShellOrDesktopWindow(L"WorkerW") == true);
    assert(akwall::IsShellOrDesktopWindow(L"Shell_TrayWnd") == true);
    assert(akwall::IsShellOrDesktopWindow(L"Chrome_WidgetWin_1") == false);
}

static void TestConfigRoundTripAndFilters() {
    akwall::Config cfg;
    cfg.wallpaperPath = L"C:\\Ak's folder\\Wallpaper\\purple-red-gaze-moewalls-com.akw";
    cfg.targetFps = 60;
    cfg.pauseOnCovered = false;
    cfg.pauseOnBattery = true;
    cfg.manualPaused = true;

    const std::string ini = akwall::SerializeConfig(cfg);
    akwall::Config parsed;
    assert(akwall::LoadConfigFromText(ini, parsed));
    assert(parsed.wallpaperPath == cfg.wallpaperPath);
    assert(parsed.targetFps == 60);
    assert(parsed.pauseOnCovered == false);
    assert(parsed.pauseOnBattery == true);
    assert(parsed.manualPaused == true);

    assert(akwall::ClampFps(24) == 30);
    assert(akwall::ClampFps(60) == 60);
    assert(akwall::IsSupportedVideoExt(L"demo.AKW") == true);
    assert(akwall::IsSupportedVideoExt(L"demo.MP4") == true);
    assert(akwall::IsSupportedVideoExt(L"clip.webm") == true);
    assert(akwall::IsSupportedVideoExt(L"wallpaper.png") == false);
    assert(akwall::IsAkwExt(L"test.akw") == true);
    assert(akwall::IsAkwExt(L"test.mp4") == false);
    assert(akwall::CompanionAkwPath(L"C:\\wall\\clip.mp4") == L"C:\\wall\\clip.akw");
}

static void TestAkwCryptoAndHeaderValidation() {
    std::array<uint8_t, 16> nonceA{};
    std::array<uint8_t, 16> nonceB{};
    assert(akwall::RandomBytes(nonceA.data(), nonceA.size()));
    assert(akwall::RandomBytes(nonceB.data(), nonceB.size()));
    assert(std::memcmp(nonceA.data(), nonceB.data(), 16) != 0);

    std::array<uint8_t, 32> skA{}, mkA{}, skB{}, mkB{};
    assert(akwall::DeriveFileStreamKey(nonceA.data(), skA, mkA));
    assert(akwall::DeriveFileStreamKey(nonceB.data(), skB, mkB));
    assert(!akwall::ConstantTimeEqual(skA.data(), skB.data(), 32));
    assert(!akwall::ConstantTimeEqual(skA.data(), mkA.data(), 32));

    // ChaCha20 multi-block (200 bytes) encrypt/decrypt + frame-nonce domain separation
    std::vector<uint8_t> plain(200);
    for (size_t i = 0; i < plain.size(); ++i) plain[i] = static_cast<uint8_t>(i * 7 + 3);
    std::vector<uint8_t> buf1 = plain;
    std::vector<uint8_t> buf2 = plain;
    auto fn0 = akwall::MakeFrameNonce(nonceA.data(), 0);
    auto fn1 = akwall::MakeFrameNonce(nonceA.data(), 1);
    akwall::ChaCha20Xor(skA.data(), 1, fn0.data(), buf1.data(), buf1.size());
    akwall::ChaCha20Xor(skA.data(), 1, fn1.data(), buf2.data(), buf2.size());
    assert(buf1 != plain);
    assert(buf1 != buf2);
    akwall::ChaCha20Xor(skA.data(), 1, fn0.data(), buf1.data(), buf1.size());
    assert(buf1 == plain);

    // DPAPI wrap/unwrap round-trip for --machine-lock mode
    std::vector<uint8_t> wrapped;
    assert(akwall::ProtectKeyDpapi(skA.data(), wrapped));
    std::array<uint8_t, 32> unwrapped{};
    assert(akwall::UnprotectKeyDpapi(wrapped.data(), wrapped.size(), unwrapped.data()));
    assert(akwall::ConstantTimeEqual(skA.data(), unwrapped.data(), 32));

    // Header + HMAC tamper check
    akwall::AkwHeader hdr{};
    hdr.width = 1920; hdr.height = 1080;
    hdr.codedWidth = akwall::Align16(hdr.width);
    hdr.codedHeight = akwall::Align16(hdr.height);
    hdr.frameCount = 2;
    hdr.frameTableOffset = sizeof(hdr) + 128;
    std::memcpy(hdr.fileNonce, nonceA.data(), 16);
    assert(akwall::ValidateAkwHeader(hdr));

    std::vector<akwall::AkwFrameEntry> entries(2);
    auto macPayload = akwall::BuildAkwMacPayload(hdr, {}, entries);
    std::array<uint8_t, 32> mac1{}, mac2{};
    assert(akwall::HmacSha256(mkA.data(), mkA.size(), macPayload.data(), macPayload.size(), mac1));
    macPayload.back() ^= 0x01;
    assert(akwall::HmacSha256(mkA.data(), mkA.size(), macPayload.data(), macPayload.size(), mac2));
    assert(!akwall::ConstantTimeEqual(mac1.data(), mac2.data(), 32));

    akwall::AkwHeader badHdr = hdr;
    badHdr.magic = 0x12345678u;
    assert(!akwall::ValidateAkwHeader(badHdr));
}

static void TestAkwCodecExactRoundTripAndFuzzGuards() {
    const int W = 128, H = 96;
    const size_t ySz = W * H, uvSz = W * (H / 2);

    std::vector<uint8_t> srcY0(ySz), srcUV0(uvSz);
    std::vector<uint8_t> srcY1(ySz), srcUV1(uvSz);
    for (int r = 0; r < H; ++r) {
        for (int c = 0; c < W; ++c) {
            srcY0[r * W + c] = static_cast<uint8_t>(20 + (r * 2 + c) % 200);
        }
    }
    for (size_t i = 0; i < uvSz; ++i) {
        srcUV0[i] = static_cast<uint8_t>(90 + (i % 70));
    }

    // Frame 1 shifts pattern by (+3, +2) plus adds a tiny bright 4x4 petal sparkle at (80, 48)
    srcY1 = srcY0;
    srcUV1 = srcUV0;
    for (int r = 2; r < H; ++r) {
        for (int c = 3; c < W; ++c) {
            srcY1[r * W + c] = srcY0[(r - 2) * W + (c - 3)];
        }
    }
    for (int r = 48; r < 52; ++r) {
        for (int c = 80; c < 84; ++c) {
            srcY1[r * W + c] = 245;
        }
    }

    std::vector<uint8_t> refY(ySz, 16), refUV(uvSz, 128), encRecY(ySz), encRecUV(uvSz);
    std::vector<uint8_t> decRefY(ySz, 16), decRefUV(uvSz, 128), decRecY(ySz), decRecUV(uvSz);
    akwall::AkwEncoderScratch ws;
    std::vector<uint8_t> pkt0, pkt1, compBuf, rawBuf;

    // Frame 0: Keyframe
    assert(akwall::EncodeAkwFrame(srcY0.data(), srcUV0.data(), refY.data(), refUV.data(),
        encRecY.data(), encRecUV.data(), W, H, 10, true, ws, pkt0));
    akwall::AkwCompressor comp;
    akwall::AkwDecompressor decomp;
    assert(comp.IsValid() && decomp.IsValid());
    assert(comp.CompressBuffer(pkt0.data(), pkt0.size(), compBuf));
    assert(decomp.DecompressExact(compBuf.data(), compBuf.size(), pkt0.size(), rawBuf));
    assert(akwall::DecodeAkwFrame(rawBuf.data(), pkt0.size(), decRefY.data(), decRefUV.data(),
        decRecY.data(), decRecUV.data(), W, H, true));
    assert(encRecY == decRecY && encRecUV == decRecUV);

    // Quality check on Frame 0 Y PSNR
    double sse0 = 0;
    for (size_t i = 0; i < ySz; ++i) {
        int d = static_cast<int>(srcY0[i]) - static_cast<int>(decRecY[i]);
        sse0 += d * d;
    }
    double psnr0 = 10.0 * std::log10((255.0 * 255.0) / (sse0 / ySz));
    assert(psnr0 > 35.0);

    // Frame 1: P-frame with motion + bright sparkle (must stay bright, not skipped!)
    refY.swap(encRecY); refUV.swap(encRecUV);
    decRefY.swap(decRecY); decRefUV.swap(decRecUV);
    assert(akwall::EncodeAkwFrame(srcY1.data(), srcUV1.data(), refY.data(), refUV.data(),
        encRecY.data(), encRecUV.data(), W, H, 10, false, ws, pkt1));
    assert(comp.CompressBuffer(pkt1.data(), pkt1.size(), compBuf));
    assert(decomp.DecompressExact(compBuf.data(), compBuf.size(), pkt1.size(), rawBuf));
    assert(akwall::DecodeAkwFrame(rawBuf.data(), pkt1.size(), decRefY.data(), decRefUV.data(),
        decRecY.data(), decRecUV.data(), W, H, false));
    assert(encRecY == decRecY && encRecUV == decRecUV);
    assert(decRecY[49 * W + 81] > 210); // Tiny moving bright petal preserved

    // Bounds/fuzz guards on corrupt packets
    std::vector<uint8_t> badPkt = pkt0;
    badPkt.pop_back();
    assert(!akwall::DecodeAkwFrame(badPkt.data(), badPkt.size(), decRefY.data(), decRefUV.data(),
        decRecY.data(), decRecUV.data(), W, H, true));
    assert(!decomp.DecompressExact(compBuf.data(), compBuf.size(), pkt1.size() + 1, rawBuf));
}

int main() {
    TestCoverCropMath();
    TestVisibilityAndPauseRules();
    TestConfigRoundTripAndFilters();
    TestAkwCryptoAndHeaderValidation();
    TestAkwCodecExactRoundTripAndFuzzGuards();
    printf("All AkWall unit tests passed!\n");
    return 0;
}
