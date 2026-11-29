# Configures and builds FeliDesk with the MSVC toolchain bundled with Visual Studio Build Tools.
param(
    [ValidateSet('Release', 'RelWithDebInfo', 'Debug')] [string]$Config = 'Release',
    [string]$Target = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio Build Tools with the C++ x64 toolset were not found.' }
$cm = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$cmake = Join-Path $cm 'CMake\bin\cmake.exe'
$ninja = Join-Path $cm 'Ninja\ninja.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'

# import the compiler environment into this PowerShell session
$env:PATH += ";${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
}

# compilers and CMake write progress to stderr; success is judged by the exit code
$ErrorActionPreference = 'Continue'
$build = Join-Path $root "build\$Config"
if (-not (Test-Path (Join-Path $build 'build.ninja'))) {
    & $cmake -S $root -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_BUILD_TYPE=$Config"
    if ($LASTEXITCODE) { throw 'CMake configuration failed.' }
}
$buildArgs = @('--build', $build)
if ($Target) { $buildArgs += @('--target', $Target) }
& $cmake @buildArgs
if ($LASTEXITCODE) { throw 'Build failed.' }
