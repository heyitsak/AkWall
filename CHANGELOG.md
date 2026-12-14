# Changelog

## [0.1.0-alpha] - 2026-12-14
### Added
- Native C++20 `Direct3D 11` + `DXGI_SWAP_EFFECT_FLIP_DISCARD` + `IMFMediaEngine` (`IMFDXGIDeviceManager`) hardware-accelerated video wallpaper engine (`AkWall.exe`).
- Windows 11 `24H2+/26H2` Raised Desktop (`Progman -> SHELLDLL_DefView`) + Windows 10 `WorkerW` host support.
- Centered aspect-fill crop math (`ComputeCoverSourceRect`), silent force-mute playback (`MF_MEDIA_ENGINE_FORCEMUTE`), 30 FPS Eco / 60 FPS Smooth modes.
- Smart auto-pause & `SetProcessWorkingSetSize` working-set trim when maximized/fullscreen windows cover the desktop, on display off, or on battery saver.
- Native Win32 tray UI (`Choose Video...`, Quick Switch playlist, Pause/Resume, FPS, Start with Windows, hot-reloading `config.ini`).
- Unit tests (`unit_tests.cpp`) for aspect-ratio cover math, monitor occlusion detection, pause state matrix, and config round-trip parsing.
