# AkWall (Alpha)

**AkWall** is an ultra-lightweight native C++20 live video wallpaper engine for Windows 11 using **Direct3D 11 + DXGI Flip SwapChain + Windows Media Foundation (`IMFMediaEngine`)** — built with zero `.NET`, zero `WebView2`, zero `CEF`, and zero external video binaries (`mpv`).

## Why AkWall?
Multi-runtime live wallpaper apps spin up Chromium/CEF/WebView2/.NET/ONNX hosts that consume hundreds of MB to gigabytes of RAM on an 8 GB laptop. **AkWall** decodes H.264/HEVC/VP9 MP4 loops directly via GPU `D3D11VA` into a DXGI swap chain hosted behind Windows 11 desktop icons (`Progman -> SHELLDLL_DefView`), automatically pausing and trimming working set when windows cover the desktop.

## Alpha Features (`v0.1.0-alpha`)
- **Zero-Copy Hardware Decode (`IMFMediaEngine` + `IMFDXGIDeviceManager`)**: Direct GPU texture transfer (`DXGI_SWAP_EFFECT_FLIP_DISCARD`), force-muted (`MF_MEDIA_ENGINE_FORCEMUTE`) with zero audio session overhead.
- **Windows 11 Raised Desktop Support (`24H2+/26H2`)**: Places D3D11 host cleanly behind `SHELLDLL_DefView` (with classic Win10 `WorkerW` fallback) so desktop icons stay crisp and clickable and `AkBar` Clear/Blur taskbars see live video behind them.
- **Smart Auto-Pause & RAM Trim**: Uses `SetWinEventHook` + `GUID_CONSOLE_DISPLAY_STATE` to pause playback cleanly and trim working set whenever maximized/fullscreen windows cover the desktop or display sleeps.
- **30 FPS Eco / 60 FPS Smooth**, quick playlist switcher, native file picker, and hot-reloading `config.ini`.

## Limitations (Alpha)
- Plays video loops (`.mp4`, `.mkv`, `.webm`, `.mov`, `.m4v`) only — interactive HTML/WebGL wallpapers are intentionally excluded to avoid Chromium/CEF memory bloat.
- Targets primary desktop display in `v0.1.0-alpha` (multi-monitor per-screen swap chains planned for beta).

## Building (MinGW-w64 / WinLibs C++20)
```powershell
.\build.ps1
.\build\unit_tests.exe
```

## CLI Usage
```powershell
.\build\AkWall.exe --video "C:\path\to\loop.mp4" --fps 30
.\build\AkWall.exe --pause
.\build\AkWall.exe --resume
.\build\AkWall.exe --quit
```

## License
MIT © 2026 Akhilesh Pratap Pandey (@heyitsak)
