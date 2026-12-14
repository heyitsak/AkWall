#include "../src/config.hpp"
#include "../src/video_engine.hpp"
#include "../src/visibility_probe.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

static bool Approx(float a, float b, float eps = 0.002f) {
    return std::fabs(a - b) <= eps;
}

static void TestCoverCropMath() {
    auto exact = akwall::ComputeCoverSourceRect(1920, 1080, 1920, 1080);
    assert(Approx(exact.left, 0.0f) && Approx(exact.top, 0.0f));
    assert(Approx(exact.right, 1.0f) && Approx(exact.bottom, 1.0f));

    // 2560x1080 ultrawide on 1920x1080 -> keepW = 1920/2560 = 0.75 -> trim 0.125 on left/right
    auto wide = akwall::ComputeCoverSourceRect(2560, 1080, 1920, 1080);
    assert(Approx(wide.left, 0.125f) && Approx(wide.right, 0.875f));
    assert(Approx(wide.top, 0.0f) && Approx(wide.bottom, 1.0f));

    // 1080x1920 portrait on 1920x1080 -> keepH = (9/16)/(16/9) = 81/256 ~= 0.3164
    auto tall = akwall::ComputeCoverSourceRect(1080, 1920, 1920, 1080);
    assert(Approx(tall.left, 0.0f) && Approx(tall.right, 1.0f));
    assert(tall.top > 0.3f && tall.bottom < 0.7f);

    // Zero dimensions guard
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
    cfg.wallpaperPath = L"C:\\Ak's folder\\Wallpaper\\purple-red-gaze-moewalls-com.mp4";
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
    assert(akwall::IsSupportedVideoExt(L"demo.MP4") == true);
    assert(akwall::IsSupportedVideoExt(L"clip.webm") == true);
    assert(akwall::IsSupportedVideoExt(L"wallpaper.png") == false);
}

int main() {
    TestCoverCropMath();
    TestVisibilityAndPauseRules();
    TestConfigRoundTripAndFilters();
    printf("All AkWall unit tests passed!\n");
    return 0;
}
