# Cross-compiles FeliDesk for Linux x86-64 from Windows with Zig (https://ziglang.org), without running anything.
#   .\scripts\build-linux.ps1 -Zig C:\path\to\zig.exe [-Target FeliDeskServer]
# The result is in build\linux\bin. Zig is only the compiler: to test the programs you need a real Linux.
param(
    [Parameter(Mandatory)] [string]$Zig,
    [string]$Target = '',
    [string]$Glibc = '2.31'   # oldest glibc the programs run on (Debian 11, Ubuntu 20.04)
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path $Zig)) { throw "zig.exe not found: $Zig" }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$cm = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$cmake = Join-Path $cm 'CMake\bin\cmake.exe'
$ninja = Join-Path $cm 'Ninja\ninja.exe'

$build = Join-Path $root 'build\linux'
$wrap = Join-Path $build 'wrap'
New-Item -ItemType Directory -Force $wrap | Out-Null
$triple = "x86_64-linux-gnu.$Glibc"
Set-Content -Encoding ascii (Join-Path $wrap 'zig-cc.cmd') "@`"$Zig`" cc -target $triple %*"
Set-Content -Encoding ascii (Join-Path $wrap 'zig-c++.cmd') "@`"$Zig`" c++ -target $triple %*"
Set-Content -Encoding ascii (Join-Path $wrap 'zig-ar.cmd') "@`"$Zig`" ar %*"
Set-Content -Encoding ascii (Join-Path $wrap 'zig-ranlib.cmd') "@`"$Zig`" ranlib %*"
$toolchain = Join-Path $build 'toolchain.cmake'
(Get-Content (Join-Path $PSScriptRoot 'linux-toolchain.cmake.in') -Raw).Replace('@WRAP@', $wrap.Replace('\', '/')) |
    Set-Content -Encoding ascii $toolchain

$env:ZIG_LOCAL_CACHE_DIR = Join-Path $build 'zig-cache'
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $build 'zig-cache'
$ErrorActionPreference = 'Continue'
if (-not (Test-Path (Join-Path $build 'build.ninja'))) {
    & $cmake -S $root -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE) { throw 'CMake configuration failed.' }
}
$args = @('--build', $build)
if ($Target) { $args += @('--target', $Target) }
& $cmake @args
if ($LASTEXITCODE) { throw 'Build failed.' }
