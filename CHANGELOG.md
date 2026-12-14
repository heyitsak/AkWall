# Changelog

## [0.2.0-alpha] - 2026-12-14
### Added
- Custom **`AKW1`** encrypted wallpaper binary container (`src/akw_format.hpp`), RFC 8439 **`ChaCha20`** + Windows `bcrypt.dll` `HMAC-SHA256` / optional DPAPI key wrapping (`src/akw_crypto.hpp`), and pure C++20 16×16 motion-compensated 4×4 integer WHT + Win32 `XPRESS_HUFF` codec (`src/akw_codec.hpp`).
- Embedded precompiled D3D11 vertex/pixel shader bytecode (`src/shaders_dxbc.hpp`, 968 B VS + 1012 B PS) with GPU BT.709 NV12→RGB conversion and centered aspect-fill cover crop (`CoverCB`).
- Offline converter CLI `AkPack.exe` (`src/akpack_main.cpp`) supporting `--q`, `--fps`, `--kf`, `--pack-dir`, and `--machine-lock`, plus automatic background packing inside `AkWall.exe` when loading raw `.mp4`/`.mkv` sources.
- Expanded unit tests covering `ChaCha20` encryption/nonces, `HMAC-SHA256` tamper checks, DPAPI key wrap/unwrap, bit-exact `AKW1` keyframe/P-frame encode-decode round-trip, bright subblock skip prevention, and bounds-checked corrupt-packet rejection.

### Changed
- Removed `IMFMediaEngine` / Media Foundation runtime dependencies completely from `AkWall.exe`, reducing active Private RAM from ~139–156 MB (`v0.1.0-alpha`) down to **~35.6 MB** (~19.5–20.5 MB active Working Set, trimming to **~0.5 MB** when auto-paused) and reducing total preset storage footprint by ~40%.

## [0.1.0-alpha] - 2026-12-14
### Added
- Native C++20 `Direct3D 11` + `DXGI_SWAP_EFFECT_FLIP_DISCARD` + `IMFMediaEngine` (`IMFDXGIDeviceManager`) hardware-accelerated video wallpaper engine (`AkWall.exe`).
- Windows 11 `24H2+/26H2` Raised Desktop (`Progman -> SHELLDLL_DefView`) + Windows 10 `WorkerW` host support.
- Centered aspect-fill crop math (`ComputeCoverSourceRect`), silent force-mute playback (`MF_MEDIA_ENGINE_FORCEMUTE`), 30 FPS Eco / 60 FPS Smooth modes.
- Smart auto-pause & `SetProcessWorkingSetSize` working-set trim when maximized/fullscreen windows cover the desktop, on display off, or on battery saver.
- Native Win32 tray UI (`Choose Video...`, Quick Switch playlist, Pause/Resume, FPS, Start with Windows, hot-reloading `config.ini`).
- Unit tests (`unit_tests.cpp`) for aspect-ratio cover math, monitor occlusion detection, pause state matrix, and config round-trip parsing.
