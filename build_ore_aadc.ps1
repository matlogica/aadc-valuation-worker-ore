<#
.SYNOPSIS
    Build ore-aadc on Windows with VS2022.

.DESCRIPTION
    Configures and builds ore-aadc with static ORE/QL and AADC.
    Uses Visual Studio 2022 generator with v143 toolset (vc143).
    Detects VS2022, Boost, and AADC SDK automatically.

.PARAMETER BoostRoot
    Path to Boost root (e.g. C:\dev\boost_1_89_0). If not set,
    searches common locations or prompts.

.PARAMETER Config
    Build configuration: Release or RelWithDebInfo. Default: asks user.

.PARAMETER Shared
    Build shared ORE/QL libraries. Default: OFF (static).

.EXAMPLE
    .\build_ore_aadc.ps1
    .\build_ore_aadc.ps1 -BoostRoot C:\dev\boost_1_89_0
    .\build_ore_aadc.ps1 -Config Release
    .\build_ore_aadc.ps1 -Config RelWithDebInfo
#>

param(
    [string]$BoostRoot = "",
    [string]$Config = "",
    [switch]$Shared
)

$ErrorActionPreference = "Stop"

# ─── Detect project root ────────────────────────────────────────────────────
$projectDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $projectDir "build"

Write-Host ""
Write-Host "=========================================================" -ForegroundColor Cyan
Write-Host "  ore-aadc Build Script" -ForegroundColor Cyan
Write-Host "=========================================================" -ForegroundColor Cyan

# ─── Find Visual Studio ─────────────────────────────────────────────────────
Write-Host ""
Write-Host "[1] Finding Visual Studio 2022..." -ForegroundColor Yellow

$vsEditions = @("Professional", "Community", "Enterprise", "BuildTools")
$vsPaths = @(
    "C:\Program Files\Microsoft Visual Studio\2022",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022"
)

$vsRoot = $null
$vsEdition = ""
foreach ($base in $vsPaths) {
    foreach ($ed in $vsEditions) {
        $candidate = Join-Path $base $ed
        if (Test-Path (Join-Path $candidate "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")) {
            $vsRoot = $candidate
            $vsEdition = $ed
            break
        }
    }
    if ($vsRoot) { break }
}

if (-not $vsRoot) {
    Write-Host "  [ERROR] Visual Studio 2022 not found." -ForegroundColor Red
    exit 1
}
Write-Host "  Found: $vsRoot ($vsEdition)" -ForegroundColor Green
Write-Host "  Generator: Visual Studio 17 2022, Toolset: v143" -ForegroundColor Green

# Ask build config if not specified
if (-not $Config) {
    Write-Host ""
    Write-Host "  Build configuration:" -ForegroundColor Yellow
    Write-Host "    1) Release          (fast, no debug symbols)" -ForegroundColor Gray
    Write-Host "    2) RelWithDebInfo   (fast + debug in VS)" -ForegroundColor Gray
    $choice = Read-Host "  Select (1/2, default=2)"
    $Config = if ($choice -eq "1") { "Release" } else { "RelWithDebInfo" }
}
Write-Host "  Config: $Config" -ForegroundColor Green
    exit 1
}

# ─── Find Boost ──────────────────────────────────────────────────────────────
Write-Host ""
Write-Host "[2] Finding Boost..." -ForegroundColor Yellow

if (-not $BoostRoot) {
    # Search common locations
    $searchPaths = @(
        "C:\dev\boost_*",
        "C:\local\boost_*",
        "C:\boost_*",
        "$env:USERPROFILE\boost_*"
    )
    foreach ($pattern in $searchPaths) {
        $found = Get-ChildItem -Path (Split-Path $pattern) -Directory -Filter (Split-Path $pattern -Leaf) -ErrorAction SilentlyContinue |
                 Sort-Object Name -Descending | Select-Object -First 1
        if ($found -and (Test-Path (Join-Path $found.FullName "boost\version.hpp"))) {
            $BoostRoot = $found.FullName
            break
        }
    }
}

if ($BoostRoot -and (Test-Path (Join-Path $BoostRoot "boost\version.hpp"))) {
    Write-Host "  Using provided: $BoostRoot" -ForegroundColor Green
} elseif ($BoostRoot -and -not (Test-Path (Join-Path $BoostRoot "boost\version.hpp"))) {
    Write-Host "  [WARN] $BoostRoot does not contain boost\version.hpp, searching..." -ForegroundColor Yellow
    $BoostRoot = ""
}
if (-not $BoostRoot -or -not (Test-Path $BoostRoot)) {
    Write-Host "  [ERROR] Boost not found." -ForegroundColor Red
    Write-Host "  Set -BoostRoot parameter or place Boost at C:\dev\boost_X_XX_X" -ForegroundColor Yellow
    Write-Host "  Download: https://www.boost.org/users/download/" -ForegroundColor Yellow
    exit 1
}

# Check version
$versionHpp = Join-Path $BoostRoot "boost\version.hpp"
if (Test-Path $versionHpp) {
    $ver = Select-String -Path $versionHpp -Pattern "#define BOOST_LIB_VERSION" | ForEach-Object {
        $_ -replace '.*"([^"]+)".*', '$1'
    }
    Write-Host "  Boost: $BoostRoot (version $ver)" -ForegroundColor Green
}

# Find library dir
$boostLibDir = Join-Path $BoostRoot "stage\lib"
if (-not (Test-Path $boostLibDir)) {
    $boostLibDir = Join-Path $BoostRoot "lib"
}
if (-not (Test-Path $boostLibDir)) {
    Write-Host "  [ERROR] Boost libraries not found at $BoostRoot\stage\lib or $BoostRoot\lib" -ForegroundColor Red
    Write-Host "  Build Boost: b2 --with-filesystem --with-thread ... link=static address-model=64" -ForegroundColor Yellow
    exit 1
}

# Detect available Boost compiler tags
$allBoostLibs = Get-ChildItem $boostLibDir -Filter "libboost_filesystem-vc*-mt-x64-*.lib" -ErrorAction SilentlyContinue
$vcTags = @()
if ($allBoostLibs) {
    foreach ($lib in $allBoostLibs) {
        if ($lib.Name -match "vc(\d+)-") { $vcTags += $Matches[1] }
    }
    $vcTags = $vcTags | Select-Object -Unique | Sort-Object
    Write-Host "  Available Boost vc tags: $($vcTags -join ', ')" -ForegroundColor Gray
}

# Always use vc143 for maximum compatibility (works with 14.29-14.44 compilers)
$hasVc143 = $vcTags | Where-Object { $_ -eq "143" -or $_.StartsWith("143") }
if ($hasVc143) {
    $boostCompiler = "-vc143"
    Write-Host "  Using: -vc143 (recommended for AADC compatibility)" -ForegroundColor Green
} else {
    # No vc143 — pick best available
    $picked = $vcTags | Select-Object -First 1
    if ($picked) {
        $boostCompiler = "-vc$picked"
        Write-Host "  [WARN] No vc143 Boost libs found. Using: -vc$picked" -ForegroundColor Yellow
        Write-Host "  For best compatibility, build Boost with vc143 toolset." -ForegroundColor Yellow
    } else {
        Write-Host "  [WARN] No Boost compiler tag detected." -ForegroundColor Yellow
    }
}

# Detect current compiler's vc tag (informational)
$expectedVcTag = ""
if ($Toolset) {
    $tsMinor = [int]($Toolset.Split('.')[1])
    $expectedVcTag = if ($tsMinor -ge 40) { "vc144" } elseif ($tsMinor -ge 30) { "vc143" } else { "vc142" }
} else {
    # Parse from cl.exe output
    $clFullOutput = cmd /c "cl 2>&1" | Out-String
    if ($clFullOutput -match "Version \d+\.(\d+)") {
        $tsMinor = [int]$Matches[1]
        $expectedVcTag = if ($tsMinor -ge 40) { "vc144" } elseif ($tsMinor -ge 30) { "vc143" } else { "vc142" }
    }
}
if ($expectedVcTag) {
    Write-Host "  Compiler vc tag: $expectedVcTag" -ForegroundColor Green
}

# Helper: build Boost for current toolset
function Build-BoostLibs {
    param([string]$BoostDir, [string[]]$Components, [string]$ToolsetVer = "")
    Write-Host "  Building Boost ($($Components.Count) components)..." -ForegroundColor Cyan
    $savedDir = Get-Location
    Set-Location $BoostDir
    if (-not (Test-Path "b2.exe")) {
        Write-Host "  Bootstrapping..." -ForegroundColor Yellow
        & .\bootstrap.bat | Out-Null
    }
    # Create user-config.jam pointing to current cl.exe
    $clPath = (Get-Command cl -ErrorAction SilentlyContinue).Source
    if ($clPath -and $ToolsetVer) {
        Set-Content -Path "user-config.jam" -Value "using msvc : $ToolsetVer : `"$clPath`" ;"
        Write-Host "  user-config.jam: msvc $ToolsetVer -> $clPath" -ForegroundColor Gray
    }
    $b2Toolset = if ($ToolsetVer) { "toolset=msvc-$ToolsetVer" } else { "toolset=msvc" }
    $userCfg = if (Test-Path "user-config.jam") { "--user-config=user-config.jam" } else { "" }
    $withArgs = ($Components | ForEach-Object { "--with-$_" }) -join " "
    $cmd = ".\b2.exe $userCfg $withArgs $b2Toolset address-model=64 link=static,shared runtime-link=shared variant=release threading=multi --stagedir=stage -j$env:NUMBER_OF_PROCESSORS stage"
    Write-Host "  $cmd" -ForegroundColor Gray
    Invoke-Expression $cmd
    Set-Location $savedDir
}

# Check if Boost libs match compiler, rebuild if needed
$needBoostBuild = $false
# system is header-only since Boost 1.69
$boostComponents = @("filesystem", "thread", "serialization", "timer", "log", "chrono", "atomic", "iostreams", "regex", "date_time")

# Info: show compiler vs Boost tag
if ($expectedVcTag -and $boostCompiler) {
    if ($boostCompiler -eq "-vc143" -and $expectedVcTag -ne "vc143") {
        Write-Host "  Note: compiler is $expectedVcTag, using vc143 Boost libs (ABI compatible)" -ForegroundColor Cyan
    }
}

# Check required components
$missing = @()
foreach ($lib in $boostComponents) {
    $found = Get-ChildItem $boostLibDir -Filter "*boost_$lib*" -ErrorAction SilentlyContinue
    if (-not $found) { $missing += $lib }
}
if ($missing.Count -gt 0) {
    Write-Host "  Missing Boost libraries: $($missing -join ', ')" -ForegroundColor Yellow
    $needBoostBuild = $true
}

# Build Boost if needed
if ($needBoostBuild) {
    $b2ToolsetVer = if ($Toolset) { $Toolset } else { "" }
    Build-BoostLibs -BoostDir $BoostRoot -Components $boostComponents -ToolsetVer $b2ToolsetVer
    # Re-detect compiler tag
    $sampleLib = Get-ChildItem $boostLibDir -Filter "libboost_filesystem-vc*-mt-x64-*.lib" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($sampleLib -and $sampleLib.Name -match "vc(\d+)-") {
        $boostCompiler = "-vc$($Matches[1])"
        Write-Host "  Boost libs rebuilt: $boostCompiler" -ForegroundColor Green
    }
}

# Final check
$missing = @()
foreach ($lib in $boostComponents) {
    $found = Get-ChildItem $boostLibDir -Filter "*boost_$lib*" -ErrorAction SilentlyContinue
    if (-not $found) { $missing += $lib }
}
if ($missing.Count -gt 0) {
    Write-Host "  [ERROR] Still missing: $($missing -join ', ')" -ForegroundColor Red
    Write-Host "    bootstrap.bat" -ForegroundColor Gray
    $withArgs = ($missing | ForEach-Object { "--with-$_" }) -join " "
    Write-Host "    b2 $withArgs address-model=64 link=static,shared variant=release threading=multi --stagedir=stage -j%NUMBER_OF_PROCESSORS% stage" -ForegroundColor Gray
    exit 1
}

# ─── Find AADC SDK ───────────────────────────────────────────────────────────
Write-Host ""
Write-Host "[3] Finding AADC SDK..." -ForegroundColor Yellow

$aadcRoot = Join-Path $projectDir "3rdparty\aadc"
if (-not (Test-Path (Join-Path $aadcRoot "include"))) {
    $aadcRoot = Join-Path $projectDir "aadc"
}
if (-not (Test-Path (Join-Path $aadcRoot "include"))) {
    Write-Host "  [ERROR] AADC SDK not found at 3rdparty\aadc or aadc\" -ForegroundColor Red
    exit 1
}
Write-Host "  AADC SDK: $aadcRoot" -ForegroundColor Green

# ─── Configure ───────────────────────────────────────────────────────────────
Write-Host ""
Write-Host "[4] Configuring CMake..." -ForegroundColor Yellow

if (Test-Path $buildDir) { Remove-Item -Path $buildDir -Recurse -Force }
New-Item -ItemType Directory -Path $buildDir -Force | Out-Null
Set-Location $buildDir

$sharedLibs = if ($Shared) { "ON" } else { "OFF" }

$cmakeArgs = @(
    ".."
    "-G", "Visual Studio 17 2022"
    "-A", "x64"
    "-T", "v143"
    "-DAADC_ROOT=$aadcRoot"
    "-DBUILD_SHARED_LIBS=$sharedLibs"
    "-DBUILD_ORE_TESTS=OFF"
    "-DBUILD_ORE_PYTHON=OFF"
    "-DBoost_ROOT=$BoostRoot"
    "-DBOOST_LIBRARYDIR=$boostLibDir"
    "-DBoost_USE_STATIC_LIBS=ON"
    "-DBoost_ARCHITECTURE=-x64"
    "-DORE_PREVENT_BOOST_AUTO_LINKING=ON"
)
if ($boostCompiler) {
    $cmakeArgs += "-DBoost_COMPILER=$boostCompiler"
}

& cmake @cmakeArgs
if ($LASTEXITCODE -ne 0) {
    Write-Host "[FAILED] CMake configure failed." -ForegroundColor Red
    exit 1
}
Write-Host "[OK] Configured." -ForegroundColor Green

Write-Host "  BOOST_ALL_NO_LIB: forced globally (CMakeLists.txt)" -ForegroundColor Green
Write-Host "  Solution: $buildDir\ore-aadc.sln" -ForegroundColor Gray

# ─── Build ───────────────────────────────────────────────────────────────────
Write-Host ""
Write-Host "[5] Building ($Config)..." -ForegroundColor Yellow

# Pre-compile known difficult files first (MSVC 14.40+/Boost 1.89 compatibility)
$difficultProjects = @("QuantLib", "QuantExt", "OREData")
$difficultFiles = @(
    "differentialevolution_mt.cpp", "lgmconvolutionsolver2.cpp",
    "crossassetmodel.cpp", "saccrtradedata.cpp", "jaggedcube.cpp",
    "yieldcurve.cpp", "fileio.cpp"
)
Write-Host "  Pre-compiling difficult files..." -ForegroundColor Yellow
foreach ($proj in $difficultProjects) {
    $vcxproj = Get-ChildItem "$buildDir\3rdparty\ORE" -Recurse -Filter "$proj.vcxproj" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($vcxproj) {
        foreach ($src in $difficultFiles) {
            # Check if this source belongs to this project
            $found = Select-String -Path $vcxproj.FullName -Pattern $src -ErrorAction SilentlyContinue
            if ($found) {
                Write-Host "    $proj/$src" -ForegroundColor Gray
                & msbuild $vcxproj.FullName /p:Configuration=$Config /p:SelectedFiles=$src /t:ClCompile /v:minimal /nologo 2>&1 | Select-String "error" | Select-Object -First 3
            }
        }
    }
}

# Full build
Write-Host "  Full build..." -ForegroundColor Yellow
    }
    & ninja $objTargets
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[FAILED] Difficult files failed to compile. Fix errors above before full build." -ForegroundColor Red
# Full build
& cmake --build . --config $Config -- /m
if ($LASTEXITCODE -ne 0) {
    Write-Host "[FAILED] Build failed." -ForegroundColor Red
    exit 1
}
Write-Host "[OK] Build succeeded." -ForegroundColor Green

# ─── Verify ──────────────────────────────────────────────────────────────────
Write-Host ""
$exePath = Join-Path $buildDir "$Config\ore-aadc.exe"
if (Test-Path $exePath) {
    $sz = [math]::Round((Get-Item $exePath).Length / 1MB, 1)
    Write-Host "  ore-aadc.exe: $sz MB" -ForegroundColor Green

    # Copy AADC DLL next to exe
    $exeDir = Split-Path $exePath
    $dllPattern = Join-Path $aadcRoot "lib\aadc-avx2-mt-vc*-x64-MD.dll"
    $dll = Get-ChildItem $dllPattern -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($dll) {
        Copy-Item $dll.FullName -Destination $exeDir -Force
        Write-Host "  Copied: $($dll.Name)" -ForegroundColor Green
    }

    $buildDlls = Get-ChildItem (Join-Path $exeDir "*.dll") -ErrorAction SilentlyContinue
    if ($buildDlls) {
        Write-Host "  Runtime DLLs: $($buildDlls.Name -join ', ')" -ForegroundColor Yellow
    } else {
        Write-Host "  No DLLs - fully static!" -ForegroundColor Green
    }
} else {
    Write-Host "  [ERROR] ore-aadc.exe not found at $exePath" -ForegroundColor Red
    # Search for it
    Get-ChildItem -Path $buildDir -Recurse -Filter "ore-aadc.exe" -ErrorAction SilentlyContinue | ForEach-Object {
        Write-Host "  Found: $($_.FullName)" -ForegroundColor Yellow
    }
    exit 1
}

Write-Host ""
Write-Host "=========================================================" -ForegroundColor Cyan
Write-Host "  Done ($Config). To debug in VS: devenv build\ore-aadc.sln" -ForegroundColor Cyan
Write-Host "  Run: cd testdata\berms && ..\..\build\$Config\ore-aadc.exe ore.xml" -ForegroundColor Cyan
Write-Host "=========================================================" -ForegroundColor Cyan
