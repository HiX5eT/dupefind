# Builds dupefind.exe with the Visual Studio toolchain found by vswhere.
# Usage:
#   .\build.ps1              # release build
#   .\build.ps1 -RunTests    # build, then run selftest + integration tests

param(
    [switch]$RunTests
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
Push-Location $root
try {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) {
        throw 'vswhere.exe not found. Install Visual Studio with the C++ workload, or build with CMake.'
    }

    $installation = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $installation) {
        throw 'No Visual Studio installation with the C++ toolchain was found.'
    }

    $vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $vcvars)) {
        throw "vcvars64.bat not found at $vcvars"
    }

    New-Item -ItemType Directory -Force build | Out-Null
    $command = "call `"$vcvars`" >nul && cl /nologo /std:c++17 /EHsc /W4 /O2 /utf-8 /D_CRT_SECURE_NO_WARNINGS src\*.cpp /Fobuild\ /Fe:dupefind.exe"

    Write-Host "Building with $installation"
    cmd /c $command
    if ($LASTEXITCODE -ne 0) {
        throw "Compiler exited with $LASTEXITCODE"
    }
    Write-Host "`nBuilt $root\dupefind.exe"

    if ($RunTests) {
        & .\dupefind.exe selftest
        if ($LASTEXITCODE -ne 0) { throw "selftest failed" }
        & powershell -NoProfile -ExecutionPolicy Bypass -File tests\integration.ps1
        if ($LASTEXITCODE -ne 0) { throw "integration tests failed" }
    }
} finally {
    Pop-Location
}
