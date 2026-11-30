# SPDX-License-Identifier: GPL-3.0-only
# Configure and build. Pass -VlcSdk to also build the VLC module.
#
#   .\scripts\build.ps1
#   .\scripts\build.ps1 -VlcSdk C:\vlc-3.0.24\sdk
#   .\scripts\build.ps1 -Clean

[CmdletBinding()]
param(
    [string]$VlcSdk = "",
    [string]$Config = "Release",
    [string]$Generator = "Visual Studio 17 2022",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build"

if ($Clean -and (Test-Path $build)) {
    Write-Host "removing $build"
    Remove-Item $build -Recurse -Force
}

$cmake = Get-Command cmake -ErrorAction SilentlyContinue
if (-not $cmake) { $cmake = "C:\Program Files\CMake\bin\cmake.exe" } else { $cmake = $cmake.Source }
if (-not (Test-Path $cmake)) { throw "cmake not found; install it or put it on PATH" }

$arguments = @("-S", $root, "-B", $build, "-G", $Generator, "-A", "x64")
if ($VlcSdk) {
    if (-not (Test-Path $VlcSdk)) { throw "VLC SDK path does not exist: $VlcSdk" }
    $arguments += "-DVLC_SDK_DIR=$($VlcSdk -replace '\\','/')"
}

Write-Host "configuring..." -ForegroundColor Cyan
& $cmake @arguments
if ($LASTEXITCODE -ne 0) { throw "configure failed" }

Write-Host "building ($Config)..." -ForegroundColor Cyan
& $cmake --build $build --config $Config
if ($LASTEXITCODE -ne 0) { throw "build failed" }

Write-Host "`nbuilt:" -ForegroundColor Green
Get-ChildItem (Join-Path $build $Config) -Include *.exe, *.dll, *.lib -Recurse -ErrorAction SilentlyContinue |
    ForEach-Object { "  {0,10:N0}  {1}" -f $_.Length, $_.Name }

if (-not $VlcSdk) {
    Write-Host "`nThe VLC module was NOT built (no -VlcSdk given)." -ForegroundColor Yellow
    Write-Host "See docs/BUILD.md section 2." -ForegroundColor Yellow
}
