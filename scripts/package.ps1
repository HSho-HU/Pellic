<#
.SYNOPSIS
  Builds the release artifacts from an already built tree: the portable zip and the installer.

.PARAMETER BuildDir    CMake build directory that contains Pellic.exe.
.PARAMETER OutDir      Output directory (created when missing).
.PARAMETER BuildNumber Fourth version component; must match the -DPELLIC_BUILD_NUMBER used to build.
.PARAMETER RequireInstaller  Fail instead of skipping when Inno Setup (ISCC.exe) is not available.

The version is read from `project(Pellic VERSION x.y.z)` in CMakeLists.txt; the result is
x.y.z.<BuildNumber>. When GITHUB_OUTPUT is set the version and file names are exported for the
workflow.
#>
[CmdletBinding()]
param(
    [string]$BuildDir = 'build',
    [string]$OutDir = 'dist',
    [ValidatePattern('^\d+$')][string]$BuildNumber = '0',
    [switch]$RequireInstaller
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDirFull = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
$outDirFull = if ([IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $root $OutDir }

$cmake = Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw
if ($cmake -notmatch 'project\(\s*Pellic\s+VERSION\s+(\d+\.\d+\.\d+)') {
    throw 'project(Pellic VERSION x.y.z) not found in CMakeLists.txt'
}
$baseVersion = $Matches[1]
$version = "$baseVersion.$BuildNumber"

$exe = Join-Path $buildDirFull 'Pellic.exe'
if (-not (Test-Path -LiteralPath $exe)) { throw "Pellic.exe not found in $buildDirFull" }
$exeVersion = (Get-Item -LiteralPath $exe).VersionInfo.FileVersion
if ($exeVersion -ne $version) {
    throw "Pellic.exe is version $exeVersion but packaging expects $version (build with -DPELLIC_BUILD_NUMBER=$BuildNumber)"
}

New-Item -ItemType Directory -Force -Path $outDirFull | Out-Null

# --- Portable zip -------------------------------------------------------------------------
$zipPath = Join-Path $outDirFull "Pellic-Portable-$version.zip"
$stage = Join-Path ([IO.Path]::GetTempPath()) ("pellic-portable-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    Copy-Item -LiteralPath $exe -Destination (Join-Path $stage 'Pellic.exe')
    Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination (Join-Path $stage 'LICENSE')
    [IO.File]::WriteAllBytes((Join-Path $stage 'portable'), [byte[]]@())
    $readme = @"
Pellic $version (portable)

Run Pellic.exe. It lives in the tray; press PrintScreen to capture.

Settings and the thumbnail cache are stored in the "data" folder next to Pellic.exe
because the file named "portable" sits beside it. Delete that file to use the standard
profile (%LOCALAPPDATA%\Pellic) instead. Captures are saved to Pictures\Pellic.

To remove Pellic, exit it from the tray and delete this folder.

Project page and documentation: see the repository README.
Released under the MIT License (LICENSE).
"@
    Set-Content -LiteralPath (Join-Path $stage 'README.txt') -Value ($readme -replace "`r?`n", "`r`n") -Encoding UTF8
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath }
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal
}
finally {
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host "Created $zipPath"

# --- Installer ----------------------------------------------------------------------------
$installerPath = Join-Path $outDirFull "Pellic-Setup-$version.exe"
$iscc = $null
$cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
if ($cmd) { $iscc = $cmd.Source }
if (-not $iscc) {
    foreach ($base in @(${env:ProgramFiles(x86)}, $env:ProgramFiles, (Join-Path $env:LOCALAPPDATA 'Programs'))) {
        if (-not $base) { continue }
        $candidate = Join-Path $base 'Inno Setup 6\ISCC.exe'
        if (Test-Path -LiteralPath $candidate) { $iscc = $candidate; break }
    }
}
$installerBuilt = $false
if ($iscc) {
    & $iscc "/DAppVersion=$version" "/DExePath=$exe" "/DLicensePath=$(Join-Path $root 'LICENSE')" "/DOutputDir=$outDirFull" (Join-Path $root 'installer\pellic.iss')
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }
    if (-not (Test-Path -LiteralPath $installerPath)) { throw "Installer not found at $installerPath" }
    $installerBuilt = $true
    Write-Host "Created $installerPath"
}
elseif ($RequireInstaller) {
    throw 'ISCC.exe (Inno Setup 6) not found'
}
else {
    Write-Warning 'ISCC.exe (Inno Setup 6) not found: installer skipped.'
}

if ($env:GITHUB_OUTPUT) {
    Add-Content -LiteralPath $env:GITHUB_OUTPUT -Value "version=$version"
    Add-Content -LiteralPath $env:GITHUB_OUTPUT -Value "prerelease=$(if ($baseVersion.StartsWith('0.')) { 'true' } else { 'false' })"
    Add-Content -LiteralPath $env:GITHUB_OUTPUT -Value "zip=$zipPath"
    if ($installerBuilt) { Add-Content -LiteralPath $env:GITHUB_OUTPUT -Value "installer=$installerPath" }
}
