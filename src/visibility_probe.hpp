#pragma once

#include <dwmapi.h>
#include <windows.h>

namespace akwall {

inline bool IsShellOrDesktopWindow(const wchar_t* cls) {
    if (!cls || !cls[0]) return true;
    return wcscmp(cls, L"Progman") == 0 ||
           wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Shell_TrayWnd") == 0 ||
           wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
           wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
           wcscmp(cls, L"ForegroundStaging") == 0 ||
           wcscmp(cls, L"MultitaskingViewFrame") == 0 ||
           wcscmp(cls, L"XamlExplorerHostIslandWindow") == 0 ||
           wcscmp(cls, L"EdgeUiInputTopWndClass") == 0;
}

inline bool RectCoversMonitor(const RECT& winRc, const RECT& monRc) {
    const int monW = monRc.right - monRc.left;
    const int monH = monRc.bottom - monRc.top;
    if (monW <= 0 || monH <= 0) return false;
    const int interL = (winRc.left > monRc.left) ? winRc.left : monRc.left;
    const int interT = (winRc.top > monRc.top) ? winRc.top : monRc.top;
    const int interR = (winRc.right < monRc.right) ? winRc.right : monRc.right;
    const int interB = (winRc.bottom < monRc.bottom) ? winRc.bottom : monRc.bottom;
    if (interR <= interL || interB <= interT) return false;
    const long long covered = static_cast<long long>(interR - interL) * (interB - interT);
    const long long total   = static_cast<long long>(monW) * monH;
    // >= 97% coverage handles borderless/maximized/Snapped-100% windows with subtle DWM drop shadows
    return covered * 100 >= total * 97;
}

inline bool IsDesktopCoveredOnMonitor(HMONITOR targetMon) {
    if (!targetMon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(targetMon, &mi)) return false;

    struct ProbeCtx {
        HMONITOR mon;
        RECT     rcMon;
        bool     covered;
    } ctx{ targetMon, mi.rcMonitor, false };

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* p = reinterpret_cast<ProbeCtx*>(lp);
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;

        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            return TRUE;
        }
        wchar_t cls[128]{};
        if (GetClassNameW(hwnd, cls, 128) <= 0 || IsShellOrDesktopWindow(cls)) return TRUE;

        if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) != p->mon) return TRUE;

        RECT rc{};
        if (!GetWindowRect(hwnd, &rc)) return TRUE;
        if (IsZoomed(hwnd) || RectCoversMonitor(rc, p->rcMon)) {
            p->covered = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    return ctx.covered;
}

inline bool IsBatterySaverEngaged() {
    SYSTEM_POWER_STATUS sps{};
    if (!GetSystemPowerStatus(&sps)) return false;
    return sps.SystemStatusFlag == 1;
}

inline bool ShouldPausePlayback(
    bool manualPaused,
    bool pauseOnCovered,
    bool desktopCovered,
    bool pauseOnBattery,
    bool batterySaverActive,
    bool displayOff) {
    if (manualPaused || displayOff) return true;
    if (pauseOnCovered && desktopCovered) return true;
    if (pauseOnBattery && batterySaverActive) return true;
    return false;
}

} // namespace akwall
