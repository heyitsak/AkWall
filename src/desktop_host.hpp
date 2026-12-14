#pragma once

#include <windows.h>

namespace akwall {

struct DesktopHostTarget {
    HWND parentHwnd = nullptr;
    HWND insertAfterHwnd = nullptr; // On Win11 24H2+/26H2 Raised Desktop, sit directly behind SHELLDLL_DefView
    bool isWin11Raised = false;
    int  width = 1920;
    int  height = 1080;
};

// Discovers the proper Windows 11 (24H2+/26H2 Raised Desktop) or Windows 10 WorkerW host
// so a Direct3D 11 Flip SwapChain window composites cleanly behind desktop icons.
inline DesktopHostTarget ResolveDesktopHostTarget() {
    DesktopHostTarget target{};
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return target;

    RECT pr{};
    if (GetClientRect(progman, &pr) && (pr.right - pr.left) > 0 && (pr.bottom - pr.top) > 0) {
        target.width = pr.right - pr.left;
        target.height = pr.bottom - pr.top;
    } else {
        target.width = GetSystemMetrics(SM_CXSCREEN);
        target.height = GetSystemMetrics(SM_CYSCREEN);
    }

    HWND defView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
    HWND childWorker = FindWindowExW(progman, nullptr, L"WorkerW", nullptr);
    if (!childWorker) {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(progman, 0x052C, 0x0D, 0x01, SMTO_NORMAL, 1000, &res);
        defView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
        childWorker = FindWindowExW(progman, nullptr, L"WorkerW", nullptr);
    }

    // Windows 11 24H2/25H2/26H2 Raised Desktop: Progman owns both SHELLDLL_DefView and WorkerW.
    if (defView && childWorker) {
        target.parentHwnd = progman;
        target.insertAfterHwnd = defView;
        target.isWin11Raised = true;
        return target;
    }

    // Windows 10 / classic fallback: top-level WorkerW immediately after SHELLDLL_DefView's parent.
    struct SearchCtx { HWND worker = nullptr; } ctx{};
    EnumWindows([](HWND top, LPARAM lp) -> BOOL {
        if (FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr)) {
            HWND nextWorker = FindWindowExW(nullptr, top, L"WorkerW", nullptr);
            if (nextWorker) {
                reinterpret_cast<SearchCtx*>(lp)->worker = nextWorker;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    if (ctx.worker) {
        target.parentHwnd = ctx.worker;
        target.insertAfterHwnd = HWND_TOP;
    } else if (defView) {
        target.parentHwnd = progman;
        target.insertAfterHwnd = defView;
    }
    return target;
}

class DesktopWallpaperHost {
public:
    bool Init(HINSTANCE hInst) {
        m_hInst = hInst;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = HostWndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = L"AkWallDesktopHostClass";
        RegisterClassExW(&wc);
        return Attach();
    }

    ~DesktopWallpaperHost() {
        Destroy();
    }

    bool Attach() {
        const DesktopHostTarget target = ResolveDesktopHostTarget();
        if (!target.parentHwnd) return false;

        m_target = target;
        if (!m_hwnd || !IsWindow(m_hwnd)) {
            m_hwnd = CreateWindowExW(
                WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP,
                L"AkWallDesktopHostClass",
                L"AkWallSurface",
                WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, target.width, target.height,
                target.parentHwnd, nullptr, m_hInst, nullptr);
        } else {
            if (GetParent(m_hwnd) != target.parentHwnd) {
                SetParent(m_hwnd, target.parentHwnd);
            }
        }
        if (!m_hwnd) return false;

        EnsureZOrderAndSize();
        return true;
    }

    void EnsureZOrderAndSize() {
        if (!m_hwnd) return;
        const DesktopHostTarget fresh = ResolveDesktopHostTarget();
        if (fresh.parentHwnd) m_target = fresh;
        SetWindowPos(
            m_hwnd,
            m_target.insertAfterHwnd ? m_target.insertAfterHwnd : HWND_TOP,
            0, 0, m_target.width, m_target.height,
            SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    void Destroy() {
        if (m_hwnd) {
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
    }

    HWND Hwnd() const { return m_hwnd; }
    int Width() const { return m_target.width; }
    int Height() const { return m_target.height; }

private:
    static LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_ERASEBKGND) return 1;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    HINSTANCE m_hInst = nullptr;
    HWND m_hwnd = nullptr;
    DesktopHostTarget m_target{};
};

} // namespace akwall
