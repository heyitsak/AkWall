#include "config.hpp"
#include "desktop_host.hpp"
#include "icon.hpp"
#include "video_engine.hpp"
#include "visibility_probe.hpp"

#include <commdlg.h>
#include <cstdio>
#include <cwchar>
#include <mmsystem.h>
#include <psapi.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <windows.h>

namespace {

constexpr UINT kTrayIconId       = 1;
constexpr UINT kWmTrayCallback   = WM_APP + 1;
constexpr UINT kWmCliReload      = WM_APP + 2;
constexpr UINT kWmPackComplete   = WM_APP + 3;
constexpr UINT_PTR kTimerFrame   = 200;
constexpr UINT_PTR kTimerVisChk  = 201;

// GUID_POWER_SAVING_STATUS & GUID_CONSOLE_DISPLAY_STATE
constexpr GUID kGuidPowerSavingStatus = {
    0xE00958C0, 0xC213, 0x4ACE, { 0xAC, 0x77, 0xFE, 0xCC, 0xED, 0x2E, 0xEE, 0xA5 }
};
constexpr GUID kGuidConsoleDisplayState = {
    0x6FE69556, 0x704A, 0x47A0, { 0x8F, 0x24, 0xC2, 0x8D, 0x93, 0x6F, 0xDA, 0x47 }
};

enum MenuCmd : UINT {
    IDM_CHOOSE_VIDEO = 3000,
    IDM_TOGGLE_PAUSE,
    IDM_FPS_30,
    IDM_FPS_60,
    IDM_TOGGLE_PAUSE_COVERED,
    IDM_TOGGLE_PAUSE_BATTERY,
    IDM_TOGGLE_AUTOSTART,
    IDM_OPEN_CONFIG,
    IDM_RELOAD_CONFIG,
    IDM_EXIT,
    IDM_PLAYLIST_BASE = 3200
};

struct AppState {
    HWND mainHwnd = nullptr;
    NOTIFYICONDATAW nid{};
    HICON trayIcon = nullptr;
    HWINEVENTHOOK hooks[4]{};
    HANDLE dirWatch = INVALID_HANDLE_VALUE;
    HPOWERNOTIFY powerNotify = nullptr;
    HPOWERNOTIFY displayNotify = nullptr;
    UINT msgTaskbarCreated = 0;

    std::wstring exePath;
    std::wstring exeDir;
    std::wstring configPath;
    std::vector<std::wstring> playlist;

    akwall::Config cfg;
    akwall::DesktopWallpaperHost host;
    akwall::VideoWallpaperEngine engine;

    bool desktopCovered = false;
    bool displayOff = false;
    bool effectivePaused = false;
    bool timerPeriodActive = false;
    bool packingInProgress = false;
    std::wstring pendingMp4;
    std::wstring pendingAkw;
};

AppState g_app;

struct PackThreadArgs {
    HWND notifyHwnd = nullptr;
    std::wstring akPackExe;
    std::wstring srcMp4;
    std::wstring dstAkw;
};

DWORD WINAPI PackWorkerThread(LPVOID param) {
    auto* args = static_cast<PackThreadArgs*>(param);
    bool ok = false;
    if (args) {
        const std::wstring cmd = L"\"" + args->akPackExe + L"\" \"" + args->srcMp4 + L"\" \"" + args->dstAkw + L"\"";
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(args->akPackExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            ok = (code == 0) && (GetFileAttributesW(args->dstAkw.c_str()) != INVALID_FILE_ATTRIBUTES);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        if (args->notifyHwnd && IsWindow(args->notifyHwnd)) {
            PostMessageW(args->notifyHwnd, kWmPackComplete, ok ? 1 : 0, 0);
        }
        delete args;
    }
    return 0;
}

void EnableDarkPopupMenus() {
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) return;
    using PFN_SetPreferredAppMode = int(WINAPI*)(int);
    using PFN_FlushMenuThemes = void(WINAPI*)();
    auto setMode = reinterpret_cast<PFN_SetPreferredAppMode>(
        reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135))));
    auto flushThemes = reinterpret_cast<PFN_FlushMenuThemes>(
        reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136))));
    if (setMode) setMode(2);
    if (flushThemes) flushThemes();
}

struct MemMb {
    double priv = 0.0;
    double ws   = 0.0;
};

MemMb QueryOwnRamMb() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return {
            static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0),
            static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0)
        };
    }
    return {};
}

std::wstring FileBaseName(const std::wstring& path) {
    if (path.empty()) return L"None";
    const size_t slash = path.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? path.substr(slash + 1) : path;
}

const wchar_t* StatusText() {
    if (g_app.packingInProgress) return L"Encrypting to .akw...";
    if (g_app.cfg.manualPaused)  return L"Paused (Manual)";
    if (g_app.effectivePaused)   return L"Paused (Auto-Saved RAM)";
    if (!g_app.engine.IsReady()) return L"No .akw Loaded";
    return (g_app.cfg.targetFps == 60) ? L"AKW1 60 FPS (Smooth)" : L"AKW1 30 FPS (Eco)";
}

void UpdateTrayTooltip() {
    const MemMb mem = QueryOwnRamMb();
    swprintf_s(
        g_app.nid.szTip,
        L"AkWall  |  %.1f MB Priv (%.1f MB WS)  |  %ls",
        mem.priv,
        mem.ws,
        StatusText());
    g_app.nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_app.nid);
}

void UpdateFrameTimer() {
    if (!g_app.mainHwnd) return;
    if (g_app.effectivePaused || !g_app.engine.IsReady()) {
        KillTimer(g_app.mainHwnd, kTimerFrame);
        if (g_app.timerPeriodActive) {
            timeEndPeriod(1);
            g_app.timerPeriodActive = false;
        }
    } else {
        if (!g_app.timerPeriodActive) {
            timeBeginPeriod(1);
            g_app.timerPeriodActive = true;
        }
        const UINT interval = (g_app.cfg.targetFps >= 60) ? 15 : 33;
        SetTimer(g_app.mainHwnd, kTimerFrame, interval, nullptr);
    }
}

void EvaluatePlaybackState() {
    HMONITOR mon = g_app.host.Hwnd()
        ? MonitorFromWindow(g_app.host.Hwnd(), MONITOR_DEFAULTTOPRIMARY)
        : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    g_app.desktopCovered = g_app.cfg.pauseOnCovered && akwall::IsDesktopCoveredOnMonitor(mon);
    const bool bat = akwall::IsBatterySaverEngaged();

    const bool shouldPause = akwall::ShouldPausePlayback(
        g_app.cfg.manualPaused,
        g_app.cfg.pauseOnCovered,
        g_app.desktopCovered,
        g_app.cfg.pauseOnBattery,
        bat,
        g_app.displayOff);

    g_app.effectivePaused = shouldPause;
    g_app.engine.SetTargetFps(g_app.cfg.targetFps);
    g_app.engine.SetPaused(shouldPause);
    UpdateFrameTimer();
    UpdateTrayTooltip();
}

void ApplyLoadedVideoIfNeeded() {
    if (g_app.cfg.wallpaperPath.empty()) {
        g_app.cfg.wallpaperPath = akwall::FindDefaultWallpaperVideo();
        if (!g_app.cfg.wallpaperPath.empty()) {
            akwall::SaveConfigFile(g_app.configPath, g_app.cfg);
        }
    }

    if (!g_app.cfg.wallpaperPath.empty() && !akwall::IsAkwExt(g_app.cfg.wallpaperPath)) {
        const std::wstring compAkw = akwall::CompanionAkwPath(g_app.cfg.wallpaperPath);
        if (GetFileAttributesW(compAkw.c_str()) != INVALID_FILE_ATTRIBUTES) {
            g_app.cfg.wallpaperPath = compAkw;
            akwall::SaveConfigFile(g_app.configPath, g_app.cfg);
        } else if (!g_app.packingInProgress &&
                   GetFileAttributesW(g_app.cfg.wallpaperPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            const std::wstring akPackExe = g_app.exeDir + L"\\AkPack.exe";
            if (GetFileAttributesW(akPackExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
                g_app.packingInProgress = true;
                g_app.pendingMp4 = g_app.cfg.wallpaperPath;
                g_app.pendingAkw = compAkw;
                auto* args = new PackThreadArgs{ g_app.mainHwnd, akPackExe, g_app.pendingMp4, g_app.pendingAkw };
                HANDLE th = CreateThread(nullptr, 0, PackWorkerThread, args, 0, nullptr);
                if (th) CloseHandle(th);
                else { delete args; g_app.packingInProgress = false; }
            }
        }
    }

    if (!g_app.cfg.wallpaperPath.empty() &&
        akwall::IsAkwExt(g_app.cfg.wallpaperPath) &&
        _wcsicmp(g_app.cfg.wallpaperPath.c_str(), g_app.engine.CurrentPath().c_str()) != 0) {
        g_app.engine.LoadVideo(g_app.cfg.wallpaperPath);
    }
    EvaluatePlaybackState();
}

void SaveAndApply() {
    akwall::SaveConfigFile(g_app.configPath, g_app.cfg);
    ApplyLoadedVideoIfNeeded();
}

void CALLBACK WinEventProc(
    HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!g_app.mainHwnd) return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE && (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd)) {
        return;
    }
    SetTimer(g_app.mainHwnd, kTimerVisChk, 45, nullptr);
}

void InstallHooks() {
    g_app.hooks[0] = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_app.hooks[1] = SetWinEventHook(
        EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr,
        WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_app.hooks[2] = SetWinEventHook(
        EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND, nullptr,
        WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_app.hooks[3] = SetWinEventHook(
        EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
        WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
}

void RemoveHooks() {
    for (auto& h : g_app.hooks) {
        if (h) { UnhookWinEvent(h); h = nullptr; }
    }
}

void RefreshPlaylist() {
    g_app.playlist.clear();
    auto pushUnique = [](std::vector<std::wstring>& dst, const std::vector<std::wstring>& src) {
        for (const auto& p : src) {
            bool dup = false;
            for (const auto& existing : dst) {
                if (_wcsicmp(existing.c_str(), p.c_str()) == 0) { dup = true; break; }
            }
            if (!dup) dst.push_back(p);
        }
    };

    if (!g_app.cfg.wallpaperPath.empty()) {
        const size_t sl = g_app.cfg.wallpaperPath.find_last_of(L"\\/");
        if (sl != std::wstring::npos) {
            pushUnique(g_app.playlist, akwall::ScanVideoFilesInDir(g_app.cfg.wallpaperPath.substr(0, sl)));
        }
    }
    pushUnique(g_app.playlist, akwall::ScanVideoFilesInDir(L"C:\\Ak's folder\\Wallpaper"));
}

void OpenVideoFilePicker(HWND owner) {
    wchar_t fileBuf[MAX_PATH]{};
    if (!g_app.cfg.wallpaperPath.empty() && g_app.cfg.wallpaperPath.size() < MAX_PATH) {
        wcscpy_s(fileBuf, g_app.cfg.wallpaperPath.c_str());
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"AkWall Encrypted & Video (*.akw;*.mp4;*.mkv;*.webm;*.mov)\0*.akw;*.mp4;*.mkv;*.webm;*.mov;*.m4v\0AkWall Encrypted (*.akw)\0*.akw\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = L"C:\\Ak's folder\\Wallpaper";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        g_app.cfg.wallpaperPath = fileBuf;
        g_app.cfg.manualPaused = false;
        SaveAndApply();
    }
}

void ShowContextMenu(HWND hwnd) {
    RefreshPlaylist();
    HMENU menu = CreatePopupMenu();
    HMENU wallSub = CreatePopupMenu();

    const MemMb mem = QueryOwnRamMb();
    wchar_t statusBuf[128]{};
    swprintf_s(statusBuf, L"AkWall v0.2.0-alpha  •  %.1f MB Priv (%.1f MB WS)  •  %ls",
               mem.priv, mem.ws, StatusText());
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, statusBuf);

    std::wstring currentLabel = L"Active: " + FileBaseName(g_app.cfg.wallpaperPath);
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, currentLabel.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING, IDM_CHOOSE_VIDEO, L"Choose Video Wallpaper...");
    const size_t maxItems = std::min<size_t>(g_app.playlist.size(), 20);
    if (maxItems == 0) {
        AppendMenuW(wallSub, MF_STRING | MF_DISABLED | MF_GRAYED, 0, L"(No videos found)");
    } else {
        for (size_t i = 0; i < maxItems; ++i) {
            const bool active = _wcsicmp(g_app.playlist[i].c_str(), g_app.cfg.wallpaperPath.c_str()) == 0;
            AppendMenuW(wallSub, MF_STRING | (active ? MF_CHECKED : 0),
                        static_cast<UINT>(IDM_PLAYLIST_BASE + i), FileBaseName(g_app.playlist[i]).c_str());
        }
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(wallSub), L"Quick Switch Wallpaper");
    AppendMenuW(menu, MF_STRING | (g_app.cfg.manualPaused ? MF_CHECKED : 0),
                IDM_TOGGLE_PAUSE, g_app.cfg.manualPaused ? L"Resume Playback" : L"Pause Playback");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g_app.cfg.targetFps == 30 ? MF_CHECKED : 0), IDM_FPS_30, L"30 FPS (Eco Low-Power)");
    AppendMenuW(menu, MF_STRING | (g_app.cfg.targetFps == 60 ? MF_CHECKED : 0), IDM_FPS_60, L"60 FPS (Smooth)");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g_app.cfg.pauseOnCovered ? MF_CHECKED : 0),
                IDM_TOGGLE_PAUSE_COVERED, L"Auto-Pause When Window Covers Desktop");
    AppendMenuW(menu, MF_STRING | (g_app.cfg.pauseOnBattery ? MF_CHECKED : 0),
                IDM_TOGGLE_PAUSE_BATTERY, L"Auto-Pause on Battery Saver");
    AppendMenuW(menu, MF_STRING | (akwall::IsAutoStartEnabled() ? MF_CHECKED : 0),
                IDM_TOGGLE_AUTOSTART, L"Start with Windows");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_OPEN_CONFIG, L"Edit config.ini");
    AppendMenuW(menu, MF_STRING, IDM_RELOAD_CONFIG, L"Reload config.ini");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Exit (Restore Static Wallpaper)");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenuEx(menu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void HandleMenuCommand(HWND hwnd, UINT id) {
    if (id >= IDM_PLAYLIST_BASE && id < IDM_PLAYLIST_BASE + 64) {
        const size_t idx = id - IDM_PLAYLIST_BASE;
        if (idx < g_app.playlist.size()) {
            g_app.cfg.wallpaperPath = g_app.playlist[idx];
            g_app.cfg.manualPaused = false;
            SaveAndApply();
        }
        return;
    }
    switch (id) {
    case IDM_CHOOSE_VIDEO:
        OpenVideoFilePicker(hwnd);
        break;
    case IDM_TOGGLE_PAUSE:
        g_app.cfg.manualPaused = !g_app.cfg.manualPaused;
        SaveAndApply();
        break;
    case IDM_FPS_30:
        g_app.cfg.targetFps = 30;
        SaveAndApply();
        break;
    case IDM_FPS_60:
        g_app.cfg.targetFps = 60;
        SaveAndApply();
        break;
    case IDM_TOGGLE_PAUSE_COVERED:
        g_app.cfg.pauseOnCovered = !g_app.cfg.pauseOnCovered;
        SaveAndApply();
        break;
    case IDM_TOGGLE_PAUSE_BATTERY:
        g_app.cfg.pauseOnBattery = !g_app.cfg.pauseOnBattery;
        SaveAndApply();
        break;
    case IDM_TOGGLE_AUTOSTART:
        akwall::SetAutoStartEnabled(!akwall::IsAutoStartEnabled(), g_app.exePath);
        break;
    case IDM_OPEN_CONFIG:
        ShellExecuteW(nullptr, L"open", g_app.configPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case IDM_RELOAD_CONFIG:
        akwall::LoadConfigFile(g_app.configPath, g_app.cfg);
        ApplyLoadedVideoIfNeeded();
        break;
    case IDM_EXIT:
        DestroyWindow(hwnd);
        break;
    default:
        break;
    }
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == g_app.msgTaskbarCreated && g_app.msgTaskbarCreated != 0) {
        Shell_NotifyIconW(NIM_ADD, &g_app.nid);
        g_app.host.Attach();
        g_app.engine.Resize(g_app.host.Width(), g_app.host.Height());
        EvaluatePlaybackState();
        return 0;
    }

    switch (msg) {
    case kWmTrayCallback:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
            ShowContextMenu(hwnd);
        } else if (LOWORD(lp) == WM_LBUTTONDBLCLK) {
            g_app.cfg.manualPaused = !g_app.cfg.manualPaused;
            SaveAndApply();
        }
        return 0;

    case kWmCliReload:
        akwall::LoadConfigFile(g_app.configPath, g_app.cfg);
        ApplyLoadedVideoIfNeeded();
        return 0;

    case kWmPackComplete:
        g_app.packingInProgress = false;
        if (wp != 0 && !g_app.pendingAkw.empty()) {
            g_app.cfg.wallpaperPath = g_app.pendingAkw;
            akwall::SaveConfigFile(g_app.configPath, g_app.cfg);
            g_app.engine.LoadVideo(g_app.cfg.wallpaperPath);
        }
        EvaluatePlaybackState();
        return 0;

    case WM_COMMAND:
        HandleMenuCommand(hwnd, LOWORD(wp));
        return 0;

    case WM_TIMER:
        if (wp == kTimerFrame) {
            g_app.engine.TickAndRender();
        } else if (wp == kTimerVisChk) {
            KillTimer(hwnd, kTimerVisChk);
            g_app.host.EnsureZOrderAndSize();
            EvaluatePlaybackState();
        }
        return 0;

    case WM_DISPLAYCHANGE:
        g_app.host.EnsureZOrderAndSize();
        g_app.engine.Resize(g_app.host.Width(), g_app.host.Height());
        EvaluatePlaybackState();
        return 0;

    case WM_POWERBROADCAST:
        if (wp == PBT_POWERSETTINGCHANGE && lp) {
            const auto* ps = reinterpret_cast<const POWERBROADCAST_SETTING*>(lp);
            if (IsEqualGUID(ps->PowerSetting, kGuidConsoleDisplayState) && ps->DataLength >= sizeof(DWORD)) {
                const DWORD st = *reinterpret_cast<const DWORD*>(ps->Data);
                g_app.displayOff = (st == 0);
            }
        }
        SetTimer(hwnd, kTimerVisChk, 50, nullptr);
        return 0;

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, kTimerFrame);
        KillTimer(hwnd, kTimerVisChk);
        if (g_app.timerPeriodActive) {
            timeEndPeriod(1);
            g_app.timerPeriodActive = false;
        }
        if (g_app.powerNotify) UnregisterPowerSettingNotification(g_app.powerNotify);
        if (g_app.displayNotify) UnregisterPowerSettingNotification(g_app.displayNotify);
        RemoveHooks();
        g_app.engine.Shutdown();
        g_app.host.Destroy();
        Shell_NotifyIconW(NIM_DELETE, &g_app.nid);
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool HandleCliArgsIfSecondary(HWND existingHwnd) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;

    bool handled = false;
    akwall::Config tmpCfg = g_app.cfg;
    bool changed = false;
    bool quitReq = false;

    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--quit") == 0) {
            quitReq = true;
            handled = true;
        } else if (_wcsicmp(argv[i], L"--video") == 0 && i + 1 < argc) {
            tmpCfg.wallpaperPath = argv[++i];
            tmpCfg.manualPaused = false;
            changed = true;
            handled = true;
        } else if (_wcsicmp(argv[i], L"--pause") == 0) {
            tmpCfg.manualPaused = true;
            changed = true;
            handled = true;
        } else if (_wcsicmp(argv[i], L"--resume") == 0) {
            tmpCfg.manualPaused = false;
            changed = true;
            handled = true;
        } else if (_wcsicmp(argv[i], L"--fps") == 0 && i + 1 < argc) {
            tmpCfg.targetFps = akwall::ClampFps(_wtoi(argv[++i]));
            changed = true;
            handled = true;
        }
    }
    LocalFree(argv);

    if (changed) {
        akwall::SaveConfigFile(g_app.configPath, tmpCfg);
        g_app.cfg = tmpCfg;
    }
    if (existingHwnd) {
        if (quitReq) PostMessageW(existingHwnd, WM_CLOSE, 0, 0);
        else PostMessageW(existingHwnd, kWmCliReload, 0, 0);
        return true;
    }
    return quitReq && handled;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    wchar_t pathBuf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, pathBuf, MAX_PATH);
    g_app.exePath = pathBuf;
    const size_t slash = g_app.exePath.find_last_of(L'\\');
    g_app.exeDir = (slash != std::wstring::npos) ? g_app.exePath.substr(0, slash) : L".";
    g_app.configPath = g_app.exeDir + L"\\config.ini";

    if (!akwall::LoadConfigFile(g_app.configPath, g_app.cfg)) {
        g_app.cfg.wallpaperPath = akwall::FindDefaultWallpaperVideo();
        akwall::SaveConfigFile(g_app.configPath, g_app.cfg);
    }

    HANDLE hMutex = CreateMutexW(nullptr, FALSE, L"Local\\AkWallSingleInstanceMutex");
    const bool alreadyRunning = (GetLastError() == ERROR_ALREADY_EXISTS);
    HWND existing = alreadyRunning ? FindWindowW(L"AkWallControlWindowClass", nullptr) : nullptr;
    if (alreadyRunning) {
        HandleCliArgsIfSecondary(existing);
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 0;
    }
    if (HandleCliArgsIfSecondary(nullptr)) {
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 0;
    }

    EnableDarkPopupMenus();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"AkWallControlWindowClass";
    RegisterClassExW(&wc);

    g_app.msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_app.mainHwnd = CreateWindowExW(
        0, wc.lpszClassName, L"AkWall", 0, 0, 0, 0, 0,
        nullptr, nullptr, hInst, nullptr);

    g_app.trayIcon = akwall::CreateAkWallTrayIcon();
    g_app.nid.cbSize = sizeof(g_app.nid);
    g_app.nid.hWnd = g_app.mainHwnd;
    g_app.nid.uID = kTrayIconId;
    g_app.nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_app.nid.uCallbackMessage = kWmTrayCallback;
    g_app.nid.hIcon = g_app.trayIcon ? g_app.trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g_app.nid.szTip, L"AkWall");
    Shell_NotifyIconW(NIM_ADD, &g_app.nid);

    g_app.host.Init(hInst);
    g_app.engine.Init(g_app.host.Hwnd(), g_app.host.Width(), g_app.host.Height());

    g_app.powerNotify = RegisterPowerSettingNotification(
        g_app.mainHwnd, &kGuidPowerSavingStatus, DEVICE_NOTIFY_WINDOW_HANDLE);
    g_app.displayNotify = RegisterPowerSettingNotification(
        g_app.mainHwnd, &kGuidConsoleDisplayState, DEVICE_NOTIFY_WINDOW_HANDLE);
    InstallHooks();
    ApplyLoadedVideoIfNeeded();

    g_app.dirWatch = FindFirstChangeNotificationW(
        g_app.exeDir.c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);

    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;

        if (g_app.dirWatch != INVALID_HANDLE_VALUE) {
            DWORD waitRes = MsgWaitForMultipleObjects(1, &g_app.dirWatch, FALSE, INFINITE, QS_ALLINPUT);
            if (waitRes == WAIT_OBJECT_0) {
                FindNextChangeNotification(g_app.dirWatch);
                Sleep(40);
                akwall::LoadConfigFile(g_app.configPath, g_app.cfg);
                ApplyLoadedVideoIfNeeded();
            }
        } else {
            WaitMessage();
        }
    }

    if (g_app.dirWatch != INVALID_HANDLE_VALUE) {
        FindCloseChangeNotification(g_app.dirWatch);
    }
    g_app.engine.Shutdown();
    g_app.host.Destroy();
    if (g_app.trayIcon) DestroyIcon(g_app.trayIcon);
    if (hMutex) CloseHandle(hMutex);
    CoUninitialize();
    return 0;
}
