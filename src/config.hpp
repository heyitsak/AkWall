#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>
#include <windows.h>

namespace akwall {

struct Config {
    std::wstring wallpaperPath;
    int  targetFps       = 30;   // 30 = Eco (low GPU), 60 = Smooth
    bool pauseOnCovered  = true; // Auto-pause when any maximized/fullscreen window covers desktop
    bool pauseOnBattery  = false;
    bool manualPaused    = false;
};

inline std::string TrimAscii(std::string s) {
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

inline std::string ToLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

inline bool ParseBool(const std::string& val, bool fallback = false) {
    const std::string v = ToLowerAscii(TrimAscii(val));
    if (v == "true" || v == "1" || v == "yes" || v == "on") return true;
    if (v == "false" || v == "0" || v == "no" || v == "off") return false;
    return fallback;
}

inline int ClampFps(int fps) {
    return (fps >= 45) ? 60 : 30;
}

inline int ParseIntClamped(const std::string& val, int minV, int maxV, int fallback) {
    try {
        int v = std::stoi(TrimAscii(val));
        return std::clamp(v, minV, maxV);
    } catch (...) {
        return fallback;
    }
}

inline bool IsSupportedVideoExt(const std::wstring& filename) {
    const size_t dot = filename.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = filename.substr(dot);
    for (wchar_t& ch : ext) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + 32);
    }
    return ext == L".mp4" || ext == L".mkv" || ext == L".webm" || ext == L".mov" || ext == L".m4v";
}

inline std::vector<std::wstring> ScanVideoFilesInDir(const std::wstring& dirPath) {
    std::vector<std::wstring> files;
    if (dirPath.empty()) return files;
    std::wstring pattern = dirPath;
    if (pattern.back() != L'\\' && pattern.back() != L'/') pattern += L'\\';
    std::wstring baseDir = pattern;
    pattern += L'*';

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return files;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && IsSupportedVideoExt(fd.cFileName)) {
            files.push_back(baseDir + fd.cFileName);
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    std::sort(files.begin(), files.end());
    return files;
}

inline std::wstring FindDefaultWallpaperVideo() {
    const wchar_t* preferred = L"C:\\Ak's folder\\Wallpaper\\purple-red-gaze-moewalls-com.mp4";
    if (GetFileAttributesW(preferred) != INVALID_FILE_ATTRIBUTES) {
        return preferred;
    }
    auto list = ScanVideoFilesInDir(L"C:\\Ak's folder\\Wallpaper");
    if (!list.empty()) return list.front();
    return L"";
}

inline bool LoadConfigFromText(const std::string& text, Config& cfg) {
    std::istringstream iss(text);
    std::string line;
    std::string section;

    while (std::getline(iss, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            std::string t = TrimAscii(line);
            if (t.empty() || t[0] == '#' || t[0] == ';') continue;
            if (t.front() == '[' && t.back() == ']') {
                section = ToLowerAscii(t.substr(1, t.size() - 2));
            }
            continue;
        }

        const std::string key = ToLowerAscii(TrimAscii(line.substr(0, eq)));
        std::string val = TrimAscii(line.substr(eq + 1));
        const size_t semi = val.find(';');
        if (semi != std::string::npos) val = TrimAscii(val.substr(0, semi));

        if (section == "akwall" || section.empty()) {
            if (key == "wallpaper_path") cfg.wallpaperPath = Utf8ToWide(val);
            else if (key == "target_fps") cfg.targetFps = ClampFps(ParseIntClamped(val, 15, 120, cfg.targetFps));
            else if (key == "pause_on_covered") cfg.pauseOnCovered = ParseBool(val, cfg.pauseOnCovered);
            else if (key == "pause_on_battery") cfg.pauseOnBattery = ParseBool(val, cfg.pauseOnBattery);
            else if (key == "manual_paused") cfg.manualPaused = ParseBool(val, cfg.manualPaused);
        }
    }
    return true;
}

inline std::string SerializeConfig(const Config& cfg) {
    std::ostringstream oss;
    oss << "; AkWall Configuration (hot-reloads automatically on save)\n\n"
        << "[AkWall]\n"
        << "wallpaper_path = " << WideToUtf8(cfg.wallpaperPath) << "\n"
        << "target_fps = " << ClampFps(cfg.targetFps) << "\n"
        << "pause_on_covered = " << (cfg.pauseOnCovered ? "true" : "false") << "\n"
        << "pause_on_battery = " << (cfg.pauseOnBattery ? "true" : "false") << "\n"
        << "manual_paused = " << (cfg.manualPaused ? "true" : "false") << "\n";
    return oss.str();
}

inline bool LoadConfigFile(const std::wstring& path, Config& cfg) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::string buf(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD readBytes = 0;
    BOOL ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &readBytes, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    buf.resize(readBytes);
    return LoadConfigFromText(buf, cfg);
}

inline bool SaveConfigFile(const std::wstring& path, const Config& cfg) {
    const std::string data = SerializeConfig(cfg);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    CloseHandle(h);
    return ok && written == data.size();
}

inline bool IsAutoStartEnabled() {
    DWORD type = 0, sz = 0;
    return RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"AkWall",
        RRF_RT_REG_SZ, &type, nullptr, &sz) == ERROR_SUCCESS;
}

inline bool SetAutoStartEnabled(bool enable, const std::wstring& exePath) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = ERROR_SUCCESS;
    if (enable) {
        const std::wstring quoted = L"\"" + exePath + L"\"";
        st = RegSetValueExW(
            hKey, L"AkWall", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(quoted.c_str()),
            static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(hKey, L"AkWall");
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

} // namespace akwall
