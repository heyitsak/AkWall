$ErrorActionPreference = 'Stop'
$env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + [Environment]::GetEnvironmentVariable("Path", "User")

$root = $PSScriptRoot
$outDir = Join-Path $root "build"
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

Write-Host "Building AkWall resources..."
$resOut = Join-Path $outDir "akwall.res"
windres "$root\src\akwall.rc" -O coff -o "$resOut"
if ($LASTEXITCODE -ne 0) { throw "akwall.rc compile failed" }

Write-Host "Building AkWall.exe..."
g++ -std=c++20 -O2 -s -Wall -Wextra -mwindows -municode -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
    "$root\src\main.cpp" "$resOut" `
    -o "$outDir\AkWall.exe" `
    -static-libgcc -static-libstdc++ `
    -lole32 -loleaut32 -luuid -luser32 -lgdi32 -lshell32 -lcomdlg32 -ldwmapi -lpsapi -ladvapi32 -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid
if ($LASTEXITCODE -ne 0) { throw "AkWall.exe build failed" }

Write-Host "Building AkWall unit_tests.exe..."
g++ -std=c++20 -O2 -Wall -Wextra -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
    "$root\tests\unit_tests.cpp" -o "$outDir\unit_tests.exe" `
    -static-libgcc -static-libstdc++ `
    -ldwmapi -ladvapi32 -lmfuuid
if ($LASTEXITCODE -ne 0) { throw "unit_tests.exe build failed" }

Write-Host "Build OK: $outDir"
Get-ChildItem $outDir -Filter "AkWall*" | Select-Object Name, @{N='KB';E={[math]::Round($_.Length/1KB,1)}} | Format-Table -AutoSize
