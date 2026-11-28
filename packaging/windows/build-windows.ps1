<#
.SYNOPSIS
  Build libkeeper for Windows: Release build, windeployqt, dist\libkeeper-<ver>-windows-<toolchain>-x64.zip
  and (if Inno Setup's ISCC.exe is found) dist\libkeeper-<ver>-setup-<toolchain>-x64.exe.
  See docs/packaging.md.

.PARAMETER Toolchain
  msvc (default; Visual Studio 2022 / Build Tools with the C++ workload) or mingw (the MinGW
  that comes with the Qt online installer, Tools\mingw*_64).

.PARAMETER QtDir
  Qt kit, e.g. C:\Qt\6.8.3\msvc2022_64 or C:\Qt\6.8.3\mingw_64. Default: $env:QT_ROOT_DIR
  (set by install-qt-action), else the newest matching kit under C:\Qt. Install the "Qt PDF"
  add-on in the Qt installer for PDF covers.

.PARAMETER VcpkgRoot
  vcpkg checkout used for zlib (default: $env:VCPKG_ROOT, then $env:VCPKG_INSTALLATION_ROOT
  which GitHub's Windows runners set). Triplet: x64-windows (msvc) / x64-mingw-dynamic (mingw).

.PARAMETER ZlibRoot
  Alternative to vcpkg: a prebuilt zlib prefix (include\zlib.h, lib\zlib.lib or libz.dll.a,
  bin\zlib1.dll). Passed as ZLIB_ROOT.

.PARAMETER NoInstaller
  Skip the Inno Setup installer even if ISCC.exe is available.
#>
[CmdletBinding()]
param(
    [ValidateSet('msvc', 'mingw')] [string] $Toolchain = 'msvc',
    [string] $QtDir = $env:QT_ROOT_DIR,
    [string] $VcpkgRoot = $(if ($env:VCPKG_ROOT) { $env:VCPKG_ROOT } else { $env:VCPKG_INSTALLATION_ROOT }),
    [string] $ZlibRoot = '',
    [string] $BuildDir = '',
    [switch] $NoInstaller
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$Root = (Resolve-Path "$PSScriptRoot\..\..").Path
if (-not $BuildDir) { $BuildDir = Join-Path $Root "build-windows-$Toolchain" }
$Dist = Join-Path $Root 'dist'
New-Item -ItemType Directory -Force -Path $BuildDir, $Dist | Out-Null

$cmakeLists = Get-Content (Join-Path $Root 'CMakeLists.txt') -Raw
if ($cmakeLists -notmatch 'project\(libkeeper VERSION ([0-9.]+)') { throw 'cannot read project(VERSION)' }
$Version = $Matches[1]

function Invoke-Checked([string] $exe, [string[]] $arguments) {
    Write-Host ">> $exe $($arguments -join ' ')"
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$exe failed with exit code $LASTEXITCODE" }
}

# --- Qt kit ----------------------------------------------------------------------------------
if (-not $QtDir) {
    $pattern = if ($Toolchain -eq 'msvc') { 'msvc20*_64' } else { 'mingw*_64' }
    $QtDir = Get-ChildItem 'C:\Qt\6.*\' -Directory -ErrorAction SilentlyContinue |
        Sort-Object { [version]($_.Name) } -Descending |
        ForEach-Object { Get-ChildItem $_.FullName -Directory -Filter $pattern } |
        Select-Object -First 1 -ExpandProperty FullName
}
if (-not $QtDir -or -not (Test-Path "$QtDir\bin\windeployqt.exe")) {
    throw "Qt kit not found; pass -QtDir C:\Qt\6.x.y\$(if ($Toolchain -eq 'msvc') {'msvc2022_64'} else {'mingw_64'})"
}
$QtToolsDir = Resolve-Path "$QtDir\..\..\Tools" -ErrorAction SilentlyContinue
Write-Host "== libkeeper $Version, Qt kit $QtDir, toolchain $Toolchain"

# --- compiler environment --------------------------------------------------------------------
if ($Toolchain -eq 'msvc') {
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $vs) { throw 'Visual Studio 2022 with the C++ workload not found' }
        # Import the variables of vcvars64.bat into this PowerShell session.
        cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
            if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
        }
    }
    $Triplet = 'x64-windows'
} else {
    if (-not (Get-Command g++.exe -ErrorAction SilentlyContinue)) {
        $mingw = Get-ChildItem "$QtToolsDir" -Directory -Filter 'mingw*_64' -ErrorAction SilentlyContinue |
            Sort-Object Name -Descending | Select-Object -First 1
        if (-not $mingw) { throw 'MinGW not found (install it with the Qt installer: Tools > MinGW)' }
        $env:PATH = "$($mingw.FullName)\bin;$env:PATH"
    }
    $Triplet = 'x64-mingw-dynamic'
}
if (-not (Get-Command ninja.exe -ErrorAction SilentlyContinue)) {
    if ($QtToolsDir -and (Test-Path "$QtToolsDir\Ninja\ninja.exe")) { $env:PATH = "$QtToolsDir\Ninja;$env:PATH" }
    else { throw 'ninja not found (Qt installer: Tools > Ninja, or winget install Ninja-build.Ninja)' }
}
if (-not (Get-Command cmake.exe -ErrorAction SilentlyContinue)) {
    if ($QtToolsDir -and (Test-Path "$QtToolsDir\CMake_64\bin\cmake.exe")) { $env:PATH = "$QtToolsDir\CMake_64\bin;$env:PATH" }
    else { throw 'cmake not found' }
}

# --- zlib ------------------------------------------------------------------------------------
# Qt's own zlib copy is internal (not exported to CMake), so zlib comes from vcpkg or ZlibRoot.
# SQLite needs nothing: the official Qt QSQLITE plugin contains SQLite, and
# LIBKEEPER_SQLITE_FUNCTIONS is OFF on Windows (see CMakeLists.txt).
$cmakeArgs = @('-S', $Root, '-B', $BuildDir, '-G', 'Ninja',
    '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_PREFIX_PATH=$QtDir", '-DBUILD_TESTING=OFF')
$ZlibDllDirs = @()
if ($ZlibRoot) {
    $cmakeArgs += "-DZLIB_ROOT=$ZlibRoot"
    $ZlibDllDirs += "$ZlibRoot\bin"
} elseif ($VcpkgRoot -and (Test-Path "$VcpkgRoot\vcpkg.exe")) {
    $vcpkgInstalled = Join-Path $BuildDir 'vcpkg_installed'
    Invoke-Checked "$VcpkgRoot\vcpkg.exe" @('install', "zlib:$Triplet", '--x-install-root', $vcpkgInstalled)
    $cmakeArgs += @("-DCMAKE_TOOLCHAIN_FILE=$VcpkgRoot\scripts\buildsystems\vcpkg.cmake",
        "-DVCPKG_TARGET_TRIPLET=$Triplet", "-DVCPKG_INSTALLED_DIR=$vcpkgInstalled",
        '-DVCPKG_MANIFEST_MODE=OFF')
    $ZlibDllDirs += "$vcpkgInstalled\$Triplet\bin"
} else {
    throw 'zlib: set VCPKG_ROOT (vcpkg checkout) or pass -ZlibRoot <prefix>'
}

# --- build + install ------------------------------------------------------------------------------
Invoke-Checked cmake $cmakeArgs
Invoke-Checked cmake @('--build', $BuildDir, '--target', 'libkeeper', 'libkeeper-cli', '--parallel')
$Stage = Join-Path $BuildDir 'stage\libkeeper'
if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
Invoke-Checked cmake @('--install', $BuildDir, '--prefix', $Stage)

# --- Qt runtime ---------------------------------------------------------------------------------
# windeployqt picks the plugins of the linked modules: platforms (qwindows), sqldrivers,
# imageformats, styles, tls (schannel + openssl backends; schannel needs no OpenSSL DLLs),
# networkinformation, iconengines. Unused SQL drivers are excluded.
$deployArgs = @('--release', '--compiler-runtime', '--no-system-d3d-compiler', '--no-opengl-sw',
    '--exclude-plugins', 'qsqlodbc,qsqlpsql,qsqlmimer,qsqlibase,qsqloci,qsqldb2,qsqlmysql',
    '--dir', $Stage, "$Stage\libkeeper.exe")
Invoke-Checked "$QtDir\bin\windeployqt.exe" $deployArgs
foreach ($dir in $ZlibDllDirs) {
    Get-ChildItem $dir -Filter '*.dll' -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^(zlib|libz|zlib1)' } |
        ForEach-Object { Copy-Item $_.FullName $Stage -Force; Write-Host "== bundled $($_.Name)" }
}
if ($Toolchain -eq 'mingw') {
    # windeployqt --compiler-runtime covers libgcc/libstdc++/libwinpthread when g++ is on PATH;
    # copy them explicitly in case it did not.
    $gccBin = Split-Path (Get-Command g++.exe).Source
    foreach ($dll in 'libgcc_s_seh-1.dll', 'libstdc++-6.dll', 'libwinpthread-1.dll') {
        if (-not (Test-Path "$Stage\$dll") -and (Test-Path "$gccBin\$dll")) { Copy-Item "$gccBin\$dll" $Stage }
    }
}
if (-not (Test-Path "$Stage\sqldrivers\qsqlite.dll")) { Write-Warning 'QSQLITE plugin missing' }
if (-not (Test-Path "$Stage\Qt6Pdf.dll")) { Write-Warning 'Qt6Pdf.dll missing (no PDF covers)' }
Copy-Item (Join-Path $Root 'LICENSE') $Stage -ErrorAction SilentlyContinue
# Licenses of the built-in hyphenation patterns (the Russian one asks binaries to carry it).
Copy-Item (Join-Path $Root 'resources\hyphenation\README.md') (Join-Path $Stage 'LICENSE-hyphenation.md') -ErrorAction SilentlyContinue

# Smoke test: the console twin must start and print its usage.
& "$Stage\libkeeper-cli.exe" --help | Select-Object -First 1

# --- zip ----------------------------------------------------------------------------------------
$Zip = Join-Path $Dist "libkeeper-$Version-windows-$Toolchain-x64.zip"
if (Test-Path $Zip) { Remove-Item $Zip }
Compress-Archive -Path $Stage -DestinationPath $Zip
Write-Host "== built $Zip"

# --- Inno Setup installer (optional) ----------------------------------------------------------
if (-not $NoInstaller) {
    $iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source
    if (-not $iscc) {
        $iscc = @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
                  "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe") |
            Where-Object { Test-Path $_ } | Select-Object -First 1
    }
    if ($iscc) {
        Invoke-Checked $iscc @("/DAppVersion=$Version", "/DSourceDir=$Stage", "/DOutputDir=$Dist",
            "/DToolchain=$Toolchain", "/DRepoRoot=$Root", (Join-Path $PSScriptRoot 'libkeeper.iss'))
    } else {
        Write-Host '== Inno Setup (ISCC.exe) not found: installer skipped'
    }
}
