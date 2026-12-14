#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace akwall {

inline constexpr uint32_t kAkwMagic          = 0x31574B41u; // "AKW1" LE
inline constexpr uint16_t kAkwVersion        = 1;
inline constexpr uint16_t kAkwCodecWhtMotion = 1;
inline constexpr uint16_t kAkwFlagMachineKey = 1u << 0;     // Stream key wrapped with Windows DPAPI

inline constexpr uint32_t kAkwFrameKeyframe  = 1u << 0;

struct AkwHeader {
    uint32_t magic            = kAkwMagic;
    uint16_t version          = kAkwVersion;
    uint16_t codecId          = kAkwCodecWhtMotion;
    uint16_t flags            = 0;
    uint16_t dpapiBlobSize    = 0;
    uint16_t width            = 0;
    uint16_t height           = 0;
    uint16_t codedWidth       = 0;
    uint16_t codedHeight      = 0;
    uint32_t fpsNum           = 30;
    uint32_t fpsDen           = 1;
    uint32_t frameCount       = 0;
    uint32_t keyframeInterval = 60;
    uint32_t reserved         = 0;
    uint64_t frameTableOffset = 0;
    uint8_t  fileNonce[16]{};
    uint8_t  macTag[32]{}; // HMAC-SHA256 over [header bytes 0..63] + dpapiBlob + frameIndexTable
};

static_assert(sizeof(AkwHeader) == 96, "AkwHeader must remain packed 96 bytes with zero implicit padding");

struct AkwFrameEntry {
    uint64_t offset         = 0;
    uint32_t encryptedSize  = 0;
    uint32_t rawPacketSize  = 0;
    uint32_t flags          = 0;
    uint32_t reserved       = 0;
};

static_assert(sizeof(AkwFrameEntry) == 24, "AkwFrameEntry size must remain 24 bytes");

inline bool ValidateAkwHeader(const AkwHeader& h) noexcept {
    if (h.magic != kAkwMagic || h.version != kAkwVersion) return false;
    if (h.codecId != kAkwCodecWhtMotion) return false;
    if (h.width == 0 || h.height == 0 || h.width > 7680 || h.height > 4320) return false;
    if ((h.width & 1) != 0 || (h.height & 1) != 0) return false;
    if (h.codedWidth < h.width || h.codedHeight < h.height) return false;
    if ((h.codedWidth & 15) != 0 || (h.codedHeight & 15) != 0) return false;
    if (h.fpsNum == 0 || h.fpsDen == 0) return false;
    if (h.frameCount == 0 || h.frameCount > 600000) return false;
    if (h.dpapiBlobSize > 4096) return false;
    if (h.frameTableOffset < sizeof(AkwHeader) + h.dpapiBlobSize) return false;
    return true;
}

inline uint16_t Align16(uint16_t v) noexcept {
    return static_cast<uint16_t>((v + 15u) & ~15u);
}

inline std::vector<uint8_t> BuildAkwMacPayload(
    const AkwHeader& h,
    const std::vector<uint8_t>& dpapiBlob,
    const std::vector<AkwFrameEntry>& entries) {
    // Authenticate header fields excluding the 32-byte macTag itself
    constexpr size_t kHdrAuthLen = offsetof(AkwHeader, macTag);
    const size_t tableBytes = entries.size() * sizeof(AkwFrameEntry);
    std::vector<uint8_t> buf(kHdrAuthLen + dpapiBlob.size() + tableBytes);
    std::memcpy(buf.data(), &h, kHdrAuthLen);
    if (!dpapiBlob.empty()) {
        std::memcpy(buf.data() + kHdrAuthLen, dpapiBlob.data(), dpapiBlob.size());
    }
    if (!entries.empty()) {
        std::memcpy(buf.data() + kHdrAuthLen + dpapiBlob.size(), entries.data(), tableBytes);
    }
    return buf;
}

} // namespace akwall
