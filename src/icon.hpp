#pragma once

#include <cstdint>
#include <windows.h>

namespace akwall {

// Generates a crisp 32x32 ARGB tray icon (deep slate frame with emerald/cyan play glyph).
inline HICON CreateAkWallTrayIcon() {
    constexpr int kSize = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = kSize;
    bi.bV5Height = -kSize;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    uint32_t* px = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0);
    HBITMAP hMask = CreateBitmap(kSize, kSize, 1, 1, nullptr);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !hMask || !px) {
        if (hColor) DeleteObject(hColor);
        if (hMask) DeleteObject(hMask);
        return nullptr;
    }

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            uint32_t col = 0x00000000;
            // Rounded square frame: x,y in [3..28]
            const bool inBox = (x >= 3 && x <= 28 && y >= 5 && y <= 26);
            const bool isCorner =
                (x < 5 && y < 7) || (x > 26 && y < 7) ||
                (x < 5 && y > 24) || (x > 26 && y > 24);
            if (inBox && !isCorner) {
                const bool border = (x == 3 || x == 28 || y == 5 || y == 26);
                col = border ? 0xEE5CE1E6u : 0xD8131A26u;
            }
            // Play triangle inside frame: x in [12..21], centered at y=15.5
            if (x >= 12 && x <= 21) {
                const int dx = x - 12;
                const int halfH = 6 - (dx * 6) / 10;
                const int dist = (y >= 16) ? (y - 16) : (15 - y);
                if (dist <= halfH) {
                    col = (x < 17) ? 0xFF38F9D7u : 0xFF43E97Bu;
                }
            }
            px[y * kSize + x] = col;
        }
    }

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = hColor;
    ii.hbmMask = hMask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    DeleteObject(hMask);
    return icon;
}

} // namespace akwall
