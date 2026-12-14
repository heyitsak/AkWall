#pragma once

#include <windows.h>
#include <compressapi.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace akwall {

inline constexpr uint8_t kAkwZigzag[16] = {
    0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15
};

// Reversible 2D 4x4 Walsh-Hadamard Forward Transform (DC/AC sum scaling = 16).
inline void Wht4x4Forward(const int16_t* src, int srcStride, int32_t out[16]) noexcept {
    int32_t tmp[16];
    for (int r = 0; r < 4; ++r) {
        const int16_t* s = src + r * srcStride;
        const int32_t p0 = s[0] + s[3], p1 = s[1] + s[2], p2 = s[1] - s[2], p3 = s[0] - s[3];
        tmp[r * 4 + 0] = p0 + p1;
        tmp[r * 4 + 1] = p3 + p2;
        tmp[r * 4 + 2] = p0 - p1;
        tmp[r * 4 + 3] = p3 - p2;
    }
    for (int c = 0; c < 4; ++c) {
        const int32_t p0 = tmp[c + 0] + tmp[c + 12], p1 = tmp[c + 4] + tmp[c + 8];
        const int32_t p2 = tmp[c + 4] - tmp[c + 8],  p3 = tmp[c + 0] - tmp[c + 12];
        out[0 + c]  = p0 + p1;
        out[4 + c]  = p3 + p2;
        out[8 + c]  = p0 - p1;
        out[12 + c] = p3 - p2;
    }
}

// Inverse 2D 4x4 WHT + clamped prediction addition.
inline void Wht4x4InverseAdd(
    const int32_t coeff[16],
    const uint8_t* pred, int predStride,
    uint8_t* dst, int dstStride) noexcept {
    int32_t tmp[16];
    for (int r = 0; r < 4; ++r) {
        const int32_t* s = coeff + r * 4;
        const int32_t p0 = s[0] + s[3], p1 = s[1] + s[2], p2 = s[1] - s[2], p3 = s[0] - s[3];
        tmp[r * 4 + 0] = p0 + p1;
        tmp[r * 4 + 1] = p3 + p2;
        tmp[r * 4 + 2] = p0 - p1;
        tmp[r * 4 + 3] = p3 - p2;
    }
    for (int c = 0; c < 4; ++c) {
        const int32_t p0 = tmp[c + 0] + tmp[c + 12], p1 = tmp[c + 4] + tmp[c + 8];
        const int32_t p2 = tmp[c + 4] - tmp[c + 8],  p3 = tmp[c + 0] - tmp[c + 12];
        const int32_t v0 = pred[0 * predStride + c] + ((p0 + p1 + 8) >> 4);
        const int32_t v1 = pred[1 * predStride + c] + ((p3 + p2 + 8) >> 4);
        const int32_t v2 = pred[2 * predStride + c] + ((p0 - p1 + 8) >> 4);
        const int32_t v3 = pred[3 * predStride + c] + ((p3 - p2 + 8) >> 4);
        dst[0 * dstStride + c] = static_cast<uint8_t>(std::clamp(v0, 0, 255));
        dst[1 * dstStride + c] = static_cast<uint8_t>(std::clamp(v1, 0, 255));
        dst[2 * dstStride + c] = static_cast<uint8_t>(std::clamp(v2, 0, 255));
        dst[3 * dstStride + c] = static_cast<uint8_t>(std::clamp(v3, 0, 255));
    }
}

class AkwCompressor {
public:
    AkwCompressor() { CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &m_handle); }
    ~AkwCompressor() { if (m_handle) CloseCompressor(m_handle); }
    AkwCompressor(const AkwCompressor&) = delete;
    AkwCompressor& operator=(const AkwCompressor&) = delete;

    bool IsValid() const noexcept { return m_handle != nullptr; }

    bool CompressBuffer(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out) const {
        if (!m_handle || !src || srcLen == 0) return false;
        SIZE_T needed = 0;
        if (!Compress(m_handle, const_cast<uint8_t*>(src), srcLen, nullptr, 0, &needed) &&
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            return false;
        }
        out.resize(needed);
        SIZE_T actual = 0;
        if (!Compress(m_handle, const_cast<uint8_t*>(src), srcLen, out.data(), out.size(), &actual)) {
            return false;
        }
        out.resize(actual);
        return true;
    }

private:
    COMPRESSOR_HANDLE m_handle = nullptr;
};

class AkwDecompressor {
public:
    AkwDecompressor() { CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &m_handle); }
    ~AkwDecompressor() { if (m_handle) CloseDecompressor(m_handle); }
    AkwDecompressor(const AkwDecompressor&) = delete;
    AkwDecompressor& operator=(const AkwDecompressor&) = delete;

    bool IsValid() const noexcept { return m_handle != nullptr; }

    bool DecompressExact(const uint8_t* src, size_t srcLen, size_t expectedRawLen, std::vector<uint8_t>& out) const {
        if (!m_handle || !src || srcLen == 0 || expectedRawLen == 0 || expectedRawLen > 32u * 1024u * 1024u) {
            return false;
        }
        if (out.size() < expectedRawLen) {
            out.resize(expectedRawLen);
        }
        SIZE_T actual = 0;
        if (!Decompress(m_handle, const_cast<uint8_t*>(src), srcLen, out.data(), expectedRawLen, &actual)) {
            return false;
        }
        return actual == expectedRawLen;
    }

private:
    DECOMPRESSOR_HANDLE m_handle = nullptr;
};

namespace codec_detail {

inline uint32_t Sad16x16(const uint8_t* a, int sa, const uint8_t* b, int sb) noexcept {
    uint32_t sum = 0;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            sum += static_cast<uint32_t>(std::abs(static_cast<int>(a[x]) - static_cast<int>(b[x])));
        }
        a += sa;
        b += sb;
    }
    return sum;
}

inline uint32_t Max4x4SadIn16x16(const uint8_t* a, int sa, const uint8_t* b, int sb) noexcept {
    uint32_t mx = 0;
    for (int by = 0; by < 16; by += 4) {
        for (int bx = 0; bx < 16; bx += 4) {
            uint32_t sub = 0;
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    sub += static_cast<uint32_t>(std::abs(
                        static_cast<int>(a[(by + r) * sa + bx + c]) -
                        static_cast<int>(b[(by + r) * sb + bx + c])));
                }
            }
            if (sub > mx) mx = sub;
        }
    }
    return mx;
}

inline void BuildIntraPred(
    uint8_t intraMode, // 0 = DC, 1 = Vertical (top row), 2 = Horizontal (left col)
    const uint8_t* recY, const uint8_t* recUV,
    int W, int mbx, int mby,
    uint8_t predY[256], uint8_t predU[64], uint8_t predV[64]) noexcept {
    const int x0 = mbx * 16, y0 = mby * 16;
    const int ux0 = mbx * 8, uy0 = mby * 8;

    if (intraMode == 1 && mby > 0) {
        const uint8_t* topY = recY + (y0 - 1) * W + x0;
        for (int r = 0; r < 16; ++r) std::memcpy(predY + r * 16, topY, 16);
        const uint8_t* topUV = recUV + (uy0 - 1) * W + ux0 * 2;
        for (int r = 0; r < 8; ++r) {
            for (int c = 0; c < 8; ++c) {
                predU[r * 8 + c] = topUV[c * 2 + 0];
                predV[r * 8 + c] = topUV[c * 2 + 1];
            }
        }
        return;
    }
    if (intraMode == 2 && mbx > 0) {
        for (int r = 0; r < 16; ++r) std::memset(predY + r * 16, recY[(y0 + r) * W + x0 - 1], 16);
        for (int r = 0; r < 8; ++r) {
            const uint8_t u = recUV[(uy0 + r) * W + (ux0 - 1) * 2 + 0];
            const uint8_t v = recUV[(uy0 + r) * W + (ux0 - 1) * 2 + 1];
            std::memset(predU + r * 8, u, 8);
            std::memset(predV + r * 8, v, 8);
        }
        return;
    }

    uint32_t dcY = 0; int cntY = 0;
    if (mby > 0) { for (int c = 0; c < 16; ++c) { dcY += recY[(y0 - 1) * W + x0 + c]; ++cntY; } }
    if (mbx > 0) { for (int r = 0; r < 16; ++r) { dcY += recY[(y0 + r) * W + x0 - 1]; ++cntY; } }
    std::memset(predY, cntY ? static_cast<uint8_t>((dcY + cntY / 2) / cntY) : 128, 256);

    uint32_t dcU = 0, dcV = 0; int cntC = 0;
    if (mby > 0) {
        for (int c = 0; c < 8; ++c) {
            dcU += recUV[(uy0 - 1) * W + (ux0 + c) * 2 + 0];
            dcV += recUV[(uy0 - 1) * W + (ux0 + c) * 2 + 1];
            ++cntC;
        }
    }
    if (mbx > 0) {
        for (int r = 0; r < 8; ++r) {
            dcU += recUV[(uy0 + r) * W + (ux0 - 1) * 2 + 0];
            dcV += recUV[(uy0 + r) * W + (ux0 - 1) * 2 + 1];
            ++cntC;
        }
    }
    std::memset(predU, cntC ? static_cast<uint8_t>((dcU + cntC / 2) / cntC) : 128, 64);
    std::memset(predV, cntC ? static_cast<uint8_t>((dcV + cntC / 2) / cntC) : 128, 64);
}

inline void ChromaMv(int mvx, int mvy, int& cmx, int& cmy) noexcept {
    cmx = (mvx >= 0) ? (mvx / 2) : -((-mvx) / 2);
    cmy = (mvy >= 0) ? (mvy / 2) : -((-mvy) / 2);
}

} // namespace codec_detail

// Reusable scratch workspace to keep AkPack allocations bounded.
struct AkwEncoderScratch {
    std::vector<uint8_t> modes;
    std::vector<int8_t>  mvs;
    std::vector<uint8_t> cbp;
    std::vector<uint8_t> intraModes;
    std::vector<int16_t> coeffs;
};

// Encodes one NV12 frame (W & H multiples of 16) and updates recY/recUV identically to the decoder.
inline bool EncodeAkwFrame(
    const uint8_t* srcY, const uint8_t* srcUV,
    const uint8_t* refY, const uint8_t* refUV,
    uint8_t* recY, uint8_t* recUV,
    int W, int H, int baseQ, bool keyframe,
    AkwEncoderScratch& ws,
    std::vector<uint8_t>& outPacket) {
    if (!srcY || !srcUV || !recY || !recUV || W <= 0 || H <= 0 || (W & 15) || (H & 15)) return false;
    if (!keyframe && (!refY || !refUV)) return false;

    const int mbW = W / 16, mbH = H / 16, numMb = mbW * mbH;
    const int qEffective = keyframe ? std::max(6, baseQ - 3) : std::clamp(baseQ, 4, 48);
    const int qUV = qEffective + 4;
    const int qStepY = std::max(1, qEffective * 8);
    const int qStepDC = std::max(1, (qEffective * 8) / 2);
    const int qStepUV = std::max(1, qUV * 8);

    const uint32_t skipSad = static_cast<uint32_t>(qEffective * 18);
    const uint32_t skipSubSad = static_cast<uint32_t>(qEffective * 6);
    const uint32_t copySad = static_cast<uint32_t>(qEffective * 22);

    ws.modes.assign((numMb + 3) / 4, 0);
    ws.mvs.clear();
    ws.cbp.clear();
    ws.intraModes.clear();
    ws.coeffs.clear();

    auto encode4x4 = [&](const uint8_t* sPtr, int sStride, const uint8_t* pPtr, int pStride,
                         uint8_t* dPtr, int dStride, int qAC, int qDC) -> bool {
        int16_t diff[16];
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                diff[r * 4 + c] = static_cast<int16_t>(sPtr[r * sStride + c]) - static_cast<int16_t>(pPtr[r * pStride + c]);
        int32_t wht[16];
        Wht4x4Forward(diff, 4, wht);
        int32_t dq[16]{};
        int16_t qv[16]{};
        int lastNz = -1;
        for (int k = 0; k < 16; ++k) {
            const int zi = kAkwZigzag[k];
            const int step = (zi == 0) ? qDC : qAC;
            const int val = wht[zi];
            const int sgn = (val < 0) ? -1 : 1;
            const int q = (std::abs(val) + step / 3) / step;
            if (q > 0) {
                qv[k] = static_cast<int16_t>(sgn * q);
                dq[zi] = static_cast<int32_t>(qv[k]) * step;
                lastNz = k;
            }
        }
        if (lastNz < 0) {
            for (int r = 0; r < 4; ++r) std::memcpy(dPtr + r * dStride, pPtr + r * pStride, 4);
            return false;
        }
        Wht4x4InverseAdd(dq, pPtr, pStride, dPtr, dStride);
        ws.coeffs.push_back(static_cast<int16_t>(lastNz));
        for (int k = 0; k <= lastNz; ++k) ws.coeffs.push_back(qv[k]);
        return true;
    };

    for (int mby = 0; mby < mbH; ++mby) {
        for (int mbx = 0; mbx < mbW; ++mbx) {
            const int idx = mby * mbW + mbx;
            const int x0 = mbx * 16, y0 = mby * 16;
            const int ux0 = mbx * 8, uy0 = mby * 8;
            const uint8_t* sY = srcY + y0 * W + x0;
            uint8_t* rY = recY + y0 * W + x0;

            uint8_t mode = 3;
            int mvx = 0, mvy = 0;

            if (!keyframe) {
                const uint8_t* p0 = refY + y0 * W + x0;
                uint32_t bestSad = codec_detail::Sad16x16(sY, W, p0, W);
                const uint32_t subSad = codec_detail::Max4x4SadIn16x16(sY, W, p0, W);
                if (bestSad <= skipSad && subSad <= skipSubSad) {
                    mode = 0;
                } else {
                    int bestX = 0, bestY = 0;
                    const int minDx = std::max(-16, -x0), maxDx = std::min(16, W - 16 - x0);
                    const int minDy = std::max(-16, -y0), maxDy = std::min(16, H - 16 - y0);
                    static constexpr int kDirs[4][2] = { {-1, 0}, {1, 0}, {0, -1}, {0, 1} };
                    for (int step = 8; step >= 1; step /= 2) {
                        bool improved = true;
                        while (improved) {
                            improved = false;
                            const int cx = bestX, cy = bestY;
                            for (const auto& d : kDirs) {
                                const int nx = cx + d[0] * step;
                                const int ny = cy + d[1] * step;
                                if (nx < minDx || nx > maxDx || ny < minDy || ny > maxDy) continue;
                                const uint32_t sad = codec_detail::Sad16x16(sY, W, refY + (y0 + ny) * W + (x0 + nx), W) + 96u;
                                if (sad < bestSad) {
                                    bestSad = sad;
                                    bestX = nx;
                                    bestY = ny;
                                    improved = true;
                                }
                            }
                        }
                    }
                    mvx = bestX;
                    mvy = bestY;
                    if (bestSad <= copySad &&
                        codec_detail::Max4x4SadIn16x16(sY, W, refY + (y0 + mvy) * W + (x0 + mvx), W) <= skipSubSad + 8u) {
                        mode = 1;
                    } else if (bestSad < static_cast<uint32_t>(qEffective * 180)) {
                        mode = 2;
                    } else {
                        mode = 3;
                    }
                }
            }

            ws.modes[idx >> 2] |= static_cast<uint8_t>((mode & 3) << ((idx & 3) * 2));

            if (mode == 0 || mode == 1) {
                if (mode == 1) {
                    ws.mvs.push_back(static_cast<int8_t>(mvx));
                    ws.mvs.push_back(static_cast<int8_t>(mvy));
                }
                const uint8_t* pY = refY + (y0 + mvy) * W + (x0 + mvx);
                for (int r = 0; r < 16; ++r) std::memcpy(rY + r * W, pY + r * W, 16);
                int cmx = 0, cmy = 0;
                codec_detail::ChromaMv(mvx, mvy, cmx, cmy);
                const uint8_t* pUV = refUV + (uy0 + cmy) * W + (ux0 + cmx) * 2;
                uint8_t* dUV = recUV + uy0 * W + ux0 * 2;
                for (int r = 0; r < 8; ++r) std::memcpy(dUV + r * W, pUV + r * W, 16);
                continue;
            }

            uint8_t predY[256], predU[64], predV[64];
            if (mode == 2) {
                ws.mvs.push_back(static_cast<int8_t>(mvx));
                ws.mvs.push_back(static_cast<int8_t>(mvy));
                const uint8_t* pY = refY + (y0 + mvy) * W + (x0 + mvx);
                for (int r = 0; r < 16; ++r) std::memcpy(predY + r * 16, pY + r * W, 16);
                int cmx = 0, cmy = 0;
                codec_detail::ChromaMv(mvx, mvy, cmx, cmy);
                const uint8_t* pUV = refUV + (uy0 + cmy) * W + (ux0 + cmx) * 2;
                for (int r = 0; r < 8; ++r) {
                    for (int c = 0; c < 8; ++c) {
                        predU[r * 8 + c] = pUV[r * W + c * 2 + 0];
                        predV[r * 8 + c] = pUV[r * W + c * 2 + 1];
                    }
                }
            } else {
                // Pick best of DC (0), Vertical (1), Horizontal (2)
                uint8_t candY[256], candU[64], candV[64];
                uint8_t bestIm = 0;
                uint32_t bestIntraSad = 0xFFFFFFFFu;
                for (uint8_t im = 0; im < 3; ++im) {
                    if (im == 1 && mby == 0) continue;
                    if (im == 2 && mbx == 0) continue;
                    codec_detail::BuildIntraPred(im, recY, recUV, W, mbx, mby, candY, candU, candV);
                    const uint32_t s = codec_detail::Sad16x16(sY, W, candY, 16);
                    if (s < bestIntraSad) {
                        bestIntraSad = s;
                        bestIm = im;
                        std::memcpy(predY, candY, 256);
                        std::memcpy(predU, candU, 64);
                        std::memcpy(predV, candV, 64);
                    }
                }
                ws.intraModes.push_back(bestIm);
            }

            uint16_t yMask = 0;
            uint8_t uvMask = 0;
            const size_t cbpPos = ws.cbp.size();
            ws.cbp.resize(cbpPos + 3);

            for (int sb = 0; sb < 16; ++sb) {
                const int sx = (sb & 3) * 4, sy = (sb >> 2) * 4;
                if (encode4x4(sY + sy * W + sx, W, predY + sy * 16 + sx, 16, rY + sy * W + sx, W, qStepY, qStepDC)) {
                    yMask |= static_cast<uint16_t>(1u << sb);
                }
            }

            uint8_t srcU8[64], srcV8[64], recU8[64], recV8[64];
            const uint8_t* sUV = srcUV + uy0 * W + ux0 * 2;
            for (int r = 0; r < 8; ++r) {
                for (int c = 0; c < 8; ++c) {
                    srcU8[r * 8 + c] = sUV[r * W + c * 2 + 0];
                    srcV8[r * 8 + c] = sUV[r * W + c * 2 + 1];
                }
            }
            for (int sb = 0; sb < 4; ++sb) {
                const int sx = (sb & 1) * 4, sy = (sb >> 1) * 4;
                if (encode4x4(srcU8 + sy * 8 + sx, 8, predU + sy * 8 + sx, 8, recU8 + sy * 8 + sx, 8, qStepUV, qStepUV)) {
                    uvMask |= static_cast<uint8_t>(1u << sb);
                }
            }
            for (int sb = 0; sb < 4; ++sb) {
                const int sx = (sb & 1) * 4, sy = (sb >> 1) * 4;
                if (encode4x4(srcV8 + sy * 8 + sx, 8, predV + sy * 8 + sx, 8, recV8 + sy * 8 + sx, 8, qStepUV, qStepUV)) {
                    uvMask |= static_cast<uint8_t>(1u << (4 + sb));
                }
            }

            uint8_t* dUV = recUV + uy0 * W + ux0 * 2;
            for (int r = 0; r < 8; ++r) {
                for (int c = 0; c < 8; ++c) {
                    dUV[r * W + c * 2 + 0] = recU8[r * 8 + c];
                    dUV[r * W + c * 2 + 1] = recV8[r * 8 + c];
                }
            }
            ws.cbp[cbpPos + 0] = static_cast<uint8_t>(yMask & 0xFF);
            ws.cbp[cbpPos + 1] = static_cast<uint8_t>(yMask >> 8);
            ws.cbp[cbpPos + 2] = uvMask;
        }
    }

    const size_t baseLen = 20 + ws.modes.size() + ws.mvs.size() + ws.cbp.size() + ws.intraModes.size();
    outPacket.resize(baseLen);
    uint8_t* p = outPacket.data() + 20;
    std::memcpy(p, ws.modes.data(), ws.modes.size()); p += ws.modes.size();
    if (!ws.mvs.empty())        { std::memcpy(p, ws.mvs.data(), ws.mvs.size()); p += ws.mvs.size(); }
    if (!ws.cbp.empty())        { std::memcpy(p, ws.cbp.data(), ws.cbp.size()); p += ws.cbp.size(); }
    if (!ws.intraModes.empty()) { std::memcpy(p, ws.intraModes.data(), ws.intraModes.size()); }

    for (int16_t v : ws.coeffs) {
        if (v >= -127 && v <= 127) {
            outPacket.push_back(static_cast<uint8_t>(static_cast<int8_t>(v)));
        } else {
            outPacket.push_back(0x80);
            const uint16_t u = static_cast<uint16_t>(v);
            outPacket.push_back(static_cast<uint8_t>(u & 0xFF));
            outPacket.push_back(static_cast<uint8_t>(u >> 8));
        }
    }

    const uint32_t hdr[5] = {
        static_cast<uint32_t>(qEffective),
        static_cast<uint32_t>(ws.mvs.size()),
        static_cast<uint32_t>(ws.cbp.size()),
        static_cast<uint32_t>(ws.intraModes.size()),
        static_cast<uint32_t>(outPacket.size() - baseLen)
    };
    std::memcpy(outPacket.data(), hdr, sizeof(hdr));
    return true;
}

// Bounds-checked decoder matching EncodeAkwFrame bit-for-bit.
inline bool DecodeAkwFrame(
    const uint8_t* pkt, size_t pktLen,
    const uint8_t* refY, const uint8_t* refUV,
    uint8_t* recY, uint8_t* recUV,
    int W, int H, bool keyframe) noexcept {
    if (!pkt || pktLen < 20 || !recY || !recUV || W <= 0 || H <= 0 || (W & 15) || (H & 15)) return false;
    if (!keyframe && (!refY || !refUV)) return false;

    uint32_t hdr[5]{};
    std::memcpy(hdr, pkt, sizeof(hdr));
    const int qY = static_cast<int>(hdr[0]);
    if (qY < 1 || qY > 64) return false;

    const int mbW = W / 16, mbH = H / 16, numMb = mbW * mbH;
    const size_t modesLen = static_cast<size_t>((numMb + 3) / 4);
    const size_t mvsLen = hdr[1], cbpLen = hdr[2], intraLen = hdr[3], coeffBytes = hdr[4];
    if (20 + modesLen + mvsLen + cbpLen + intraLen + coeffBytes != pktLen) return false;

    const uint8_t* modes = pkt + 20;
    const int8_t* mvs = reinterpret_cast<const int8_t*>(modes + modesLen);
    const int8_t* mvsEnd = mvs + mvsLen;
    const uint8_t* cbp = reinterpret_cast<const uint8_t*>(mvsEnd);
    const uint8_t* cbpEnd = cbp + cbpLen;
    const uint8_t* intraPtr = cbpEnd;
    const uint8_t* intraEnd = intraPtr + intraLen;
    const uint8_t* cb = intraEnd;
    const uint8_t* cbEnd = pkt + pktLen;

    const int qUV = qY + 4;
    const int qStepY = std::max(1, qY * 8);
    const int qStepDC = std::max(1, (qY * 8) / 2);
    const int qStepUV = std::max(1, qUV * 8);

    auto readI16 = [&](int16_t& out) noexcept -> bool {
        if (cb >= cbEnd) return false;
        const uint8_t b = *cb++;
        if (b != 0x80) {
            out = static_cast<int8_t>(b);
            return true;
        }
        if (cb + 2 > cbEnd) return false;
        const uint16_t u = static_cast<uint16_t>(cb[0]) | (static_cast<uint16_t>(cb[1]) << 8);
        cb += 2;
        out = static_cast<int16_t>(u);
        return true;
    };

    auto dec4x4 = [&](const uint8_t* pred, int ps, uint8_t* dst, int ds, int qAC, int qDC) noexcept -> bool {
        int16_t lastNz = 0;
        if (!readI16(lastNz) || lastNz < 0 || lastNz > 15) return false;
        int32_t dq[16]{};
        for (int k = 0; k <= lastNz; ++k) {
            int16_t qv = 0;
            if (!readI16(qv)) return false;
            const int zi = kAkwZigzag[k];
            dq[zi] = static_cast<int32_t>(qv) * ((zi == 0) ? qDC : qAC);
        }
        Wht4x4InverseAdd(dq, pred, ps, dst, ds);
        return true;
    };

    for (int mby = 0; mby < mbH; ++mby) {
        for (int mbx = 0; mbx < mbW; ++mbx) {
            const int idx = mby * mbW + mbx;
            const int x0 = mbx * 16, y0 = mby * 16;
            const int ux0 = mbx * 8, uy0 = mby * 8;
            const uint8_t mode = (modes[idx >> 2] >> ((idx & 3) * 2)) & 3;
            if (keyframe && mode != 3) return false;

            uint8_t* rY = recY + y0 * W + x0;
            uint8_t* dUV = recUV + uy0 * W + ux0 * 2;

            if (mode == 0 || mode == 1) {
                int mvx = 0, mvy = 0;
                if (mode == 1) {
                    if (mvs + 2 > mvsEnd) return false;
                    mvx = *mvs++;
                    mvy = *mvs++;
                }
                const int rx = std::clamp(x0 + mvx, 0, W - 16);
                const int ry = std::clamp(y0 + mvy, 0, H - 16);
                const uint8_t* pY = refY + ry * W + rx;
                for (int r = 0; r < 16; ++r) std::memcpy(rY + r * W, pY + r * W, 16);

                int cmx = 0, cmy = 0;
                codec_detail::ChromaMv(mvx, mvy, cmx, cmy);
                const int urx = std::clamp(ux0 + cmx, 0, (W / 2) - 8);
                const int ury = std::clamp(uy0 + cmy, 0, (H / 2) - 8);
                const uint8_t* pUV = refUV + ury * W + urx * 2;
                for (int r = 0; r < 8; ++r) std::memcpy(dUV + r * W, pUV + r * W, 16);
                continue;
            }

            uint8_t predY[256], predU[64], predV[64];
            if (mode == 2) {
                if (mvs + 2 > mvsEnd) return false;
                const int mvx = *mvs++, mvy = *mvs++;
                const int rx = std::clamp(x0 + mvx, 0, W - 16);
                const int ry = std::clamp(y0 + mvy, 0, H - 16);
                const uint8_t* pY = refY + ry * W + rx;
                for (int r = 0; r < 16; ++r) std::memcpy(predY + r * 16, pY + r * W, 16);

                int cmx = 0, cmy = 0;
                codec_detail::ChromaMv(mvx, mvy, cmx, cmy);
                const int urx = std::clamp(ux0 + cmx, 0, (W / 2) - 8);
                const int ury = std::clamp(uy0 + cmy, 0, (H / 2) - 8);
                const uint8_t* pUV = refUV + ury * W + urx * 2;
                for (int r = 0; r < 8; ++r) {
                    for (int c = 0; c < 8; ++c) {
                        predU[r * 8 + c] = pUV[r * W + c * 2 + 0];
                        predV[r * 8 + c] = pUV[r * W + c * 2 + 1];
                    }
                }
            } else {
                if (intraPtr >= intraEnd) return false;
                const uint8_t im = *intraPtr++;
                if (im > 2) return false;
                codec_detail::BuildIntraPred(im, recY, recUV, W, mbx, mby, predY, predU, predV);
            }

            if (cbp + 3 > cbpEnd) return false;
            const uint16_t yMask = static_cast<uint16_t>(cbp[0]) | (static_cast<uint16_t>(cbp[1]) << 8);
            const uint8_t uvMask = cbp[2];
            cbp += 3;

            for (int sb = 0; sb < 16; ++sb) {
                const int sx = (sb & 3) * 4, sy = (sb >> 2) * 4;
                if (yMask & (1u << sb)) {
                    if (!dec4x4(predY + sy * 16 + sx, 16, rY + sy * W + sx, W, qStepY, qStepDC)) return false;
                } else {
                    for (int r = 0; r < 4; ++r) std::memcpy(rY + (sy + r) * W + sx, predY + (sy + r) * 16 + sx, 4);
                }
            }

            uint8_t recU8[64], recV8[64];
            for (int sb = 0; sb < 4; ++sb) {
                const int sx = (sb & 1) * 4, sy = (sb >> 1) * 4;
                if (uvMask & (1u << sb)) {
                    if (!dec4x4(predU + sy * 8 + sx, 8, recU8 + sy * 8 + sx, 8, qStepUV, qStepUV)) return false;
                } else {
                    for (int r = 0; r < 4; ++r) std::memcpy(recU8 + (sy + r) * 8 + sx, predU + (sy + r) * 8 + sx, 4);
                }
            }
            for (int sb = 0; sb < 4; ++sb) {
                const int sx = (sb & 1) * 4, sy = (sb >> 1) * 4;
                if (uvMask & (1u << (4 + sb))) {
                    if (!dec4x4(predV + sy * 8 + sx, 8, recV8 + sy * 8 + sx, 8, qStepUV, qStepUV)) return false;
                } else {
                    for (int r = 0; r < 4; ++r) std::memcpy(recV8 + (sy + r) * 8 + sx, predV + (sy + r) * 8 + sx, 4);
                }
            }

            for (int r = 0; r < 8; ++r) {
                for (int c = 0; c < 8; ++c) {
                    dUV[r * W + c * 2 + 0] = recU8[r * 8 + c];
                    dUV[r * W + c * 2 + 1] = recV8[r * 8 + c];
                }
            }
        }
    }
    return mvs == mvsEnd && cbp == cbpEnd && intraPtr == intraEnd && cb == cbEnd;
}

} // namespace akwall
