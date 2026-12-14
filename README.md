# AkWall (Alpha)

**AkWall** is a native C++20 encrypted live wallpaper engine for Windows 11 powered by a custom **`AKW1` motion-block codec + ChaCha20 streaming container** and a minimal **Direct3D 11 (`DXGI_SWAP_EFFECT_FLIP_DISCARD`)** renderer — with **zero Media Foundation runtime**, zero `WebView2`, zero `CEF`, zero `.NET`, and zero external video binaries (`mpv`).

## Why AkWall?
Even hardware-accelerated `IMFMediaEngine` players map heavy OS media pipelines (`Windows.Media.dll`, `MFMediaEngine.dll`, `mfcore.dll`, `igd11dxva64.dll`) and reference-frame heaps (~139–250 MB Private RAM). **AkWall v0.2.0-alpha** replaces Media Foundation at runtime completely with an exclusive encrypted **`.akw`** binary format and precompiled D3D11 NV12 shaders (`1.9 KB` bytecode):

- **~35.6 MB Private RAM (~19.5–20.5 MB active Working Set)** during 1080p60 playback (**~4× less committed memory** than `v0.1.0-alpha`)
- **~0.5 MB Working Set** when auto-paused behind maximized windows
- **Smaller `.akw` files than source `.mp4`s** (strips audio + compresses 16×16 motion-compensated 4×4 WHT blocks via native Win32 `XPRESS_HUFF`)
- **Streaming `ChaCha20` encryption + `HMAC-SHA256` verification**: decrypts only one packet (~4–26 KB) per frame inside `AkWall.exe`; VLC/Chrome/media players cannot read `.akw`

## Alpha Features (`v0.2.0-alpha`)
- **Custom `AKW1` Codec & Engine (`AkWall.exe`)**: Double-buffered NV12 ring (`~6 MB`), integer 4×4 Walsh-Hadamard transform + 16×16 motion vectors, native `Decompress` (`cabinet.dll`), and embedded precompiled DXBC shaders with BT.709 color + cover-crop constant buffer.
- **Encrypted Packer (`AkPack.exe`)**: Offline `.mp4`/`.mkv`/`.webm`/`.mov` → `.akw` converter (also triggered automatically in the background if you select a raw `.mp4` inside `AkWall`). Supports portable engine-locked keys (default) or Windows DPAPI machine/user locking (`--machine-lock`).
- **Windows 11 Raised Desktop Support (`24H2+/26H2`)**: Places D3D11 flip swap chain cleanly behind `SHELLDLL_DefView` (with classic Win10 `WorkerW` fallback) so desktop icons stay crisp and `AkBar` Clear/Blur taskbars see live video behind them.
- **Smart Auto-Pause & RAM Trim**: Pauses cleanly when maximized/fullscreen windows cover the desktop, display turns off, or battery saver engages (`timeBeginPeriod(1)` only while actively playing).

## Building (MinGW-w64 / WinLibs C++20)
```powershell
.\build.ps1
.\build\unit_tests.exe
```

## Packing & Usage
```powershell
# Convert an MP4/MKV loop once into encrypted .akw
.\build\AkPack.exe "C:\path\to\loop.mp4" "C:\path\to\loop.akw" --q 12

# Optional: lock .akw to this specific Windows user + PC via DPAPI
.\build\AkPack.exe "C:\path\to\loop.mp4" --machine-lock

# Run AkWall (loads .akw directly; auto-packs .mp4 on first select)
.\build\AkWall.exe --video "C:\path\to\loop.akw" --fps 60
.\build\AkWall.exe --pause
.\build\AkWall.exe --resume
.\build\AkWall.exe --quit
```

## License
MIT © 2026 Akhilesh Pratap Pandey (@heyitsak)
