$ErrorActionPreference = 'Stop'
$env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + [Environment]::GetEnvironmentVariable("Path", "User")

$root = $PSScriptRoot
$outDir = Join-Path $root "build"
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

Write-Host "Building AkWall resources..."
$resOut = Join-Path $outDir "akwall.res"
windres "$root\src\akwall.rc" -O coff -o "$resOut"
if ($LASTEXITCODE -ne 0) { throw "akwall.rc compile failed" }

Write-Host "Building AkWall.exe (Zero MediaFoundation custom AKW1 engine)..."
g++ -std=c++20 -O2 -s -Wall -Wextra -mwindows -municode -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
    "$root\src\main.cpp" "$resOut" `
    -o "$outDir\AkWall.exe" `
    -static-libgcc -static-libstdc++ `
    -lole32 -loleaut32 -luuid -luser32 -lgdi32 -lshell32 -lcomdlg32 -ldwmapi -lpsapi -ladvapi32 -ld3d11 -ldxgi -ldxguid -lcabinet -lbcrypt -lcrypt32 -lwinmm
if ($LASTEXITCODE -ne 0) { throw "AkWall.exe build failed" }

Write-Host "Building AkPack.exe (Offline .mp4 -> encrypted .akw packer)..."
g++ -std=c++20 -O2 -s -Wall -Wextra -municode -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
    "$root\src\akpack_main.cpp" `
    -o "$outDir\AkPack.exe" `
    -static-libgcc -static-libstdc++ `
    -lole32 -luuid -lmfplat -lmfreadwrite -lmfuuid -lcabinet -lbcrypt -lcrypt32
if ($LASTEXITCODE -ne 0) { throw "AkPack.exe build failed" }

Write-Host "Building AkWall unit_tests.exe..."
g++ -std=c++20 -O2 -Wall -Wextra -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
    "$root\tests\unit_tests.cpp" -o "$root\build\unit_tests.exe" `
    -static-libgcc -static-libstdc++ `
    -ldwmapi -ladvapi32 -ld3d11 -ldxgi -ldxguid -lcabinet -lbcrypt -lcrypt32
if ($LASTEXITCODE -ne 0) { throw "unit_tests.exe build failed" }

Write-Host "Build OK: $outDir"
Get-ChildItem $outDir -Filter "Ak*" | Select-Object Name, @{N='KB';E={[math]::Round($_.Length/1KB,1)}} | Format-Table -AutoSize
