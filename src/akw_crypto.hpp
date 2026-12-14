#pragma once

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace akwall {

namespace detail {

inline uint32_t LoadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

inline void StoreLe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

inline uint32_t RotL32(uint32_t v, int n) noexcept {
    return (v << n) | (v >> (32 - n));
}

inline void QuarterRound(uint32_t& a, uint32_t& b, uint32_t& c, uint32_t& d) noexcept {
    a += b; d = RotL32(d ^ a, 16);
    c += d; b = RotL32(b ^ c, 12);
    a += b; d = RotL32(d ^ a, 8);
    c += d; b = RotL32(b ^ c, 7);
}

inline void ChaCha20Block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64]) noexcept {
    static constexpr uint32_t kConst[4] = { 0x61707865u, 0x3320646Eu, 0x79622D32u, 0x6B206574u };
    uint32_t st[16]{
        kConst[0], kConst[1], kConst[2], kConst[3],
        LoadLe32(key + 0),  LoadLe32(key + 4),  LoadLe32(key + 8),  LoadLe32(key + 12),
        LoadLe32(key + 16), LoadLe32(key + 20), LoadLe32(key + 24), LoadLe32(key + 28),
        counter,
        LoadLe32(nonce + 0), LoadLe32(nonce + 4), LoadLe32(nonce + 8)
    };
    uint32_t x[16];
    std::memcpy(x, st, sizeof(x));

    for (int i = 0; i < 10; ++i) {
        QuarterRound(x[0], x[4], x[8],  x[12]);
        QuarterRound(x[1], x[5], x[9],  x[13]);
        QuarterRound(x[2], x[6], x[10], x[14]);
        QuarterRound(x[3], x[7], x[11], x[15]);
        QuarterRound(x[0], x[5], x[10], x[15]);
        QuarterRound(x[1], x[6], x[11], x[12]);
        QuarterRound(x[2], x[7], x[8],  x[13]);
        QuarterRound(x[3], x[4], x[9],  x[14]);
    }
    for (int i = 0; i < 16; ++i) {
        StoreLe32(out + i * 4, x[i] + st[i]);
    }
}

} // namespace detail

// RFC 8439 ChaCha20 XOR stream cipher (in-place or distinct output).
inline void ChaCha20Xor(
    const uint8_t key[32],
    uint32_t initialCounter,
    const uint8_t nonce[12],
    uint8_t* data,
    size_t len) noexcept {
    uint8_t block[64]{};
    uint32_t counter = initialCounter;
    size_t offset = 0;
    while (offset < len) {
        detail::ChaCha20Block(key, counter++, nonce, block);
        const size_t n = std::min<size_t>(64, len - offset);
        for (size_t i = 0; i < n; ++i) {
            data[offset + i] ^= block[i];
        }
        offset += n;
    }
    SecureZeroMemory(block, sizeof(block));
}

inline std::array<uint8_t, 12> MakeFrameNonce(const uint8_t fileNonce[16], uint32_t frameIdx) noexcept {
    std::array<uint8_t, 12> n{};
    std::memcpy(n.data(), fileNonce, 8);
    const uint32_t mixed = detail::LoadLe32(fileNonce + 8) ^ frameIdx;
    detail::StoreLe32(n.data() + 8, mixed);
    return n;
}

inline bool RandomBytes(uint8_t* out, size_t len) noexcept {
    if (!out || len == 0) return false;
    return BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

inline bool HmacSha256(
    const uint8_t* key, size_t keyLen,
    const uint8_t* data, size_t dataLen,
    std::array<uint8_t, 32>& outMac) noexcept {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
        return false;
    }
    bool ok = false;
    DWORD objLen = 0, cbData = 0;
    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cbData, 0) == 0) {
        std::vector<uint8_t> hashObj(objLen);
        if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen,
                const_cast<PUCHAR>(key), static_cast<ULONG>(keyLen), 0) == 0) {
            if ((!dataLen || BCryptHashData(hHash, const_cast<PUCHAR>(data), static_cast<ULONG>(dataLen), 0) == 0) &&
                BCryptFinishHash(hHash, outMac.data(), static_cast<ULONG>(outMac.size()), 0) == 0) {
                ok = true;
            }
            BCryptDestroyHash(hHash);
        }
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

inline bool ConstantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len) noexcept {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

// Engine-bound key derivation mixes domain-separated words with per-file nonce via HMAC-SHA256.
inline std::array<uint8_t, 32> EngineMasterSecret() noexcept {
    static constexpr uint8_t kPartA[16] = {
        0xA4, 0x6B, 0x19, 0xD2, 0x73, 0x4E, 0x91, 0x05,
        0xC8, 0x3A, 0xF1, 0x67, 0x22, 0x8D, 0x5B, 0xE0
    };
    static constexpr uint8_t kPartB[16] = {
        0x59, 0xC1, 0x8E, 0x37, 0x14, 0xB6, 0x2D, 0x9A,
        0x4F, 0x03, 0x7E, 0xD8, 0x62, 0xA5, 0x11, 0x48
    };
    std::array<uint8_t, 32> out{};
    for (size_t i = 0; i < 16; ++i) {
        out[i]      = static_cast<uint8_t>(kPartA[i] ^ 0x5Au);
        out[i + 16] = static_cast<uint8_t>(kPartB[i] ^ 0xA5u);
    }
    return out;
}

inline bool DeriveFileStreamKey(
    const uint8_t fileNonce[16],
    std::array<uint8_t, 32>& outStreamKey,
    std::array<uint8_t, 32>& outMacKey) noexcept {
    auto master = EngineMasterSecret();
    static constexpr char kStreamTag[] = "AKW1-STREAM-KEY";
    static constexpr char kMacTag[]    = "AKW1-MAC-KEY";

    std::vector<uint8_t> msgStream(16 + sizeof(kStreamTag) - 1);
    std::memcpy(msgStream.data(), fileNonce, 16);
    std::memcpy(msgStream.data() + 16, kStreamTag, sizeof(kStreamTag) - 1);

    std::vector<uint8_t> msgMac(16 + sizeof(kMacTag) - 1);
    std::memcpy(msgMac.data(), fileNonce, 16);
    std::memcpy(msgMac.data() + 16, kMacTag, sizeof(kMacTag) - 1);

    const bool ok =
        HmacSha256(master.data(), master.size(), msgStream.data(), msgStream.size(), outStreamKey) &&
        HmacSha256(master.data(), master.size(), msgMac.data(), msgMac.size(), outMacKey);
    SecureZeroMemory(master.data(), master.size());
    return ok;
}

inline bool ProtectKeyDpapi(const uint8_t rawKey[32], std::vector<uint8_t>& outBlob) noexcept {
    DATA_BLOB inBlob{ 32, const_cast<BYTE*>(rawKey) };
    DATA_BLOB entropy{ 8, reinterpret_cast<BYTE*>(const_cast<char*>("AkW1DpAp")) };
    DATA_BLOB wrapped{};
    if (!CryptProtectData(&inBlob, L"AkWall", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &wrapped)) {
        return false;
    }
    outBlob.assign(wrapped.pbData, wrapped.pbData + wrapped.cbData);
    LocalFree(wrapped.pbData);
    return true;
}

inline bool UnprotectKeyDpapi(const uint8_t* blob, size_t blobLen, uint8_t outKey[32]) noexcept {
    if (!blob || blobLen == 0) return false;
    DATA_BLOB inBlob{ static_cast<DWORD>(blobLen), const_cast<BYTE*>(blob) };
    DATA_BLOB entropy{ 8, reinterpret_cast<BYTE*>(const_cast<char*>("AkW1DpAp")) };
    DATA_BLOB raw{};
    if (!CryptUnprotectData(&inBlob, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &raw)) {
        return false;
    }
    const bool ok = (raw.cbData == 32);
    if (ok) std::memcpy(outKey, raw.pbData, 32);
    SecureZeroMemory(raw.pbData, raw.cbData);
    LocalFree(raw.pbData);
    return ok;
}

} // namespace akwall
