<#
.SYNOPSIS
  Builds the Microsoft Store package: dist\Pellic-<x.y.z.0>.msix (unsigned; the Store signs it).

.PARAMETER BuildDir   CMake build directory (default: build).
.PARAMETER OutDir     Output directory (default: dist, created when missing).
.PARAMETER SkipBuild  Package the Pellic.exe already in BuildDir instead of configuring and building Release.

The version is read from `project(Pellic VERSION x.y.z)` in CMakeLists.txt and becomes x.y.z.0
(the Store reserves the fourth part; PELLIC_BUILD_NUMBER is ignored). The layout is staged in
<BuildDir>\msix\layout: Pellic.exe, AppxManifest.xml (from packaging\msix\AppxManifest.xml.in) and
packaging\msix\Assets, indexed into resources.pri by makepri.exe. makeappx.exe (Windows SDK) validates the manifest while packing, and the
package is unpacked again to compare its file list with the layout. Nothing is installed or signed.
#>
[CmdletBinding()]
param(
    [string]$BuildDir = 'build',
    [string]$OutDir = 'dist',
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDirFull = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
$outDirFull = if ([IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $root $OutDir }

$cmake = Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw
if ($cmake -notmatch 'project\(\s*Pellic\s+VERSION\s+(\d+\.\d+\.\d+)') {
    throw 'project(Pellic VERSION x.y.z) not found in CMakeLists.txt'
}
$msixVersion = "$($Matches[1]).0"

# --- Build (Release, build number 0 so FileVersion matches the package version) ---------------
if (-not $SkipBuild) {
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        $vsPath = $null
        if (Test-Path -LiteralPath $vswhere) {
            $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        }
        if (-not $vsPath) { throw 'MSVC not found: run this from a Developer PowerShell / vcvars64 environment' }
        $vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
        cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
            if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2] }
        }
    }
    & cmake -S $root -B $buildDirFull -G Ninja -DCMAKE_BUILD_TYPE=Release -DPELLIC_BUILD_NUMBER=0
    if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }
    & cmake --build $buildDirFull
    if ($LASTEXITCODE -ne 0) { throw 'cmake build failed' }
}

$exe = Join-Path $buildDirFull 'Pellic.exe'
if (-not (Test-Path -LiteralPath $exe)) { throw "Pellic.exe not found in $buildDirFull" }
$exeVersion = (Get-Item -LiteralPath $exe).VersionInfo.FileVersion
if ($exeVersion -ne $msixVersion) {
    throw "Pellic.exe is version $exeVersion but the package expects $msixVersion (build with -DPELLIC_BUILD_NUMBER=0)"
}

# --- makeappx.exe -------------------------------------------------------------------------------
$makeappx = $null
$cmd = Get-Command makeappx.exe -ErrorAction SilentlyContinue
if ($cmd) { $makeappx = $cmd.Source }
if (-not $makeappx) {
    $kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
    if (Test-Path -LiteralPath $kits) {
        $makeappx = Get-ChildItem -LiteralPath $kits -Directory |
            Where-Object { $_.Name -match '^10\.' } |
            Sort-Object { [version]$_.Name } -Descending |
            ForEach-Object { Join-Path $_.FullName 'x64\makeappx.exe' } |
            Where-Object { Test-Path -LiteralPath $_ } |
            Select-Object -First 1
    }
}
if (-not $makeappx) { throw 'makeappx.exe not found (install the Windows 10/11 SDK)' }
$makepri = Join-Path (Split-Path -Parent $makeappx) 'makepri.exe'
if (-not (Test-Path -LiteralPath $makepri)) { throw "makepri.exe not found next to $makeappx" }

# --- Layout -------------------------------------------------------------------------------------
$layout = Join-Path $buildDirFull 'msix\layout'
if (Test-Path -LiteralPath $layout) {
    # Only files of a previous run (no directory removal), so stale assets cannot slip in.
    Get-ChildItem -LiteralPath $layout -File -Recurse | Remove-Item -Force
}
New-Item -ItemType Directory -Force -Path (Join-Path $layout 'Assets') | Out-Null
Copy-Item -LiteralPath $exe -Destination (Join-Path $layout 'Pellic.exe')
$assets = Join-Path $root 'packaging\msix\Assets'
if (-not (Test-Path -LiteralPath $assets)) { throw "Assets missing: $assets (run scripts\generate-msix-assets.ps1)" }
Copy-Item -Path (Join-Path $assets '*.png') -Destination (Join-Path $layout 'Assets')

$template = Get-Content -LiteralPath (Join-Path $root 'packaging\msix\AppxManifest.xml.in') -Raw -Encoding UTF8
$manifest = $template.Replace('@PELLIC_MSIX_VERSION@', $msixVersion)
if ($manifest -match '@[A-Z_]+@') { throw "Unreplaced placeholder in manifest: $($Matches[0])" }
[IO.File]::WriteAllText((Join-Path $layout 'AppxManifest.xml'), $manifest, (New-Object Text.UTF8Encoding($false)))

# --- resources.pri: lets Windows pick the scale-/targetsize-qualified logos listed in the manifest
$priConfig = Join-Path $buildDirFull 'msix\priconfig.xml'
$priFile = Join-Path $layout 'resources.pri'
if (Test-Path -LiteralPath $priConfig) { Remove-Item -LiteralPath $priConfig }
& $makepri createconfig /cf $priConfig /dq ja-JP /o
if ($LASTEXITCODE -ne 0) { throw "makepri createconfig failed with exit code $LASTEXITCODE" }
& $makepri new /pr $layout /cf $priConfig /mn (Join-Path $layout 'AppxManifest.xml') /of $priFile /o
if ($LASTEXITCODE -ne 0) { throw "makepri new failed with exit code $LASTEXITCODE" }

# --- Pack and validate --------------------------------------------------------------------------
New-Item -ItemType Directory -Force -Path $outDirFull | Out-Null
$msix = Join-Path $outDirFull "Pellic-$msixVersion.msix"
if (Test-Path -LiteralPath $msix) { Remove-Item -LiteralPath $msix }
& $makeappx pack /d $layout /p $msix /o
if ($LASTEXITCODE -ne 0) { throw "makeappx pack failed with exit code $LASTEXITCODE" }

# Unpack again: proves the package opens and holds every staged file.
$verify = Join-Path $buildDirFull 'msix\verify'
New-Item -ItemType Directory -Force -Path $verify | Out-Null
& $makeappx unpack /p $msix /d $verify /o
if ($LASTEXITCODE -ne 0) { throw "makeappx unpack failed with exit code $LASTEXITCODE" }
$expected = Get-ChildItem -LiteralPath $layout -File -Recurse | ForEach-Object { $_.FullName.Substring($layout.Length + 1) }
foreach ($rel in $expected) {
    if (-not (Test-Path -LiteralPath (Join-Path $verify $rel))) { throw "Package is missing $rel" }
}

$size = (Get-Item -LiteralPath $msix).Length
Write-Host ("Created {0} ({1:N0} bytes, version {2}, unsigned)" -f $msix, $size, $msixVersion)
