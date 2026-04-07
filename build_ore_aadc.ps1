<#
.SYNOPSIS
    Build ore-aadc on Windows with VS2022 and Ninja.

.DESCRIPTION
    Configures and builds ore-aadc with static ORE/QL and AADC.
    Detects VS2022 (Community, Professional, or Build Tools),
    Boost, and AADC SDK automatically.

.PARAMETER BoostRoot
    Path to Boost root (e.g. C:\dev\boost_1_89_0). If not set,
    searches common locations or prompts.

.PARAMETER Toolset
    MSVC toolset version: "14.29" (vc142), "14.39" (vc143), or
    empty for default. Default: empty (uses latest installed).

.PARAMETER Shared
    Build shared ORE/QL libraries. Default: OFF (static).

.EXAMPLE
    .\build_ore_aadc.ps1
    .\build_ore_aadc.ps1 -BoostRoot C:\dev\boost_1_89_0
    .\build_ore_aadc.ps1 -Toolset 14.29
#>

param(
    [string]$BoostRoot = "",
    [string]$Toolset = "",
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
Write-Host "[1] Finding Visual Studio..." -ForegroundColor Yellow

$vsEditions = @("Professional", "Community", "Enterprise", "BuildTools")
$vsPaths = @(
    "C:\Program Files\Microsoft Visual Studio\2022",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022"
)

$vsRoot = $null
foreach ($base in $vsPaths) {
    foreach ($ed in $vsEditions) {
        $candidate = Join-Path $base $ed
        $module = Join-Path $candidate "Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
        if (Test-Path $module) {
            $vsRoot = $candidate
            Write-Host "  Found: $vsRoot ($ed)" -ForegroundColor Green
            break
        }
    }
    if ($vsRoot) { break }
}

if (-not $vsRoot) {
    Write-Host "  [ERROR] Visual Studio 2022 not found." -ForegroundColor Red
    exit 1
}

# Setup dev environment
$vsModule = Join-Path $vsRoot "Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Import-Module $vsModule

$devCmdArgs = "-arch=amd64"
if ($Toolset) {
    $devCmdArgs += " -vcvars_ver=$Toolset"
    Write-Host "  Toolset: $Toolset" -ForegroundColor Cyan
}

Enter-VsDevShell -VsInstallPath $vsRoot -SkipAutomaticLocation -DevCmdArguments $devCmdArgs

# Add Ninja to PATH
$ninjaDir = Join-Path $vsRoot "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
if (Test-Path (Join-Path $ninjaDir "ninja.exe")) {
    $env:PATH = "$ninjaDir;$env:PATH"
}

# Verify compiler
try {
    $clOutput = (cl 2>&1 | Out-String).Split("`n") | Select-Object -First 1
    Write-Host "  Compiler: $clOutput" -ForegroundColor Green
} catch {
    Write-Host "  Compiler: cl available (version check skipped)" -ForegroundColor Green
}

# Check Ninja
if (Get-Command ninja -ErrorAction SilentlyContinue) {
    Write-Host "  Ninja: found" -ForegroundColor Green
} else {
    Write-Host "  [ERROR] Ninja not found. Install: choco install ninja" -ForegroundColor Red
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

# Detect Boost compiler tag (prefer matching expectedVcTag if multiple exist)
$boostCompiler = ""
$allBoostLibs = Get-ChildItem $boostLibDir -Filter "libboost_filesystem-vc*-mt-x64-*.lib" -ErrorAction SilentlyContinue
if ($allBoostLibs) {
    # Collect all vc tags present
    $vcTags = @()
    foreach ($lib in $allBoostLibs) {
        if ($lib.Name -match "vc(\d+)-") { $vcTags += $Matches[1] }
    }
    $vcTags = $vcTags | Select-Object -Unique | Sort-Object -Descending
    # Pick the one matching expectedVcTag, or latest
    $picked = $vcTags | Where-Object { "vc$_" -eq $expectedVcTag -or "vc$_".StartsWith($expectedVcTag) } | Select-Object -First 1
    if (-not $picked) { $picked = $vcTags | Select-Object -First 1 }
    if ($picked) {
        $boostCompiler = "-vc$picked"
        Write-Host "  Boost libs: $boostCompiler (available: $($vcTags -join ', '))" -ForegroundColor Green
    }
} else {
    Write-Host "  [WARN] Could not detect Boost compiler tag." -ForegroundColor Yellow
}

# Detect current compiler's vc tag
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

# Check toolset compatibility
if ($boostCompiler -and $expectedVcTag -and -not $boostCompiler.StartsWith("-$expectedVcTag")) {
    $boostVcTag = $boostCompiler.TrimStart('-')
    $targetTag = if ($expectedVcTag) { $expectedVcTag } else { "current toolset" }
    Write-Host "  [WARN] Boost libs are $boostVcTag but compiler is $targetTag" -ForegroundColor Yellow
    $answer = Read-Host "  Rebuild Boost for $targetTag? (Y/n)"
    if ($answer -ne "n" -and $answer -ne "N") {
        $needBoostBuild = $true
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
    "-G", "Ninja"
    "-DCMAKE_BUILD_TYPE=Release"
    "-DCMAKE_C_COMPILER=cl"
    "-DCMAKE_CXX_COMPILER=cl"
    "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"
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

# Verify BOOST_ALL_NO_LIB in all compile commands
$ccJson = Join-Path $buildDir "compile_commands.json"
if (Test-Path $ccJson) {
    $commands = Get-Content $ccJson | ConvertFrom-Json
    $total = $commands.Count
    $withMacro = ($commands | Where-Object { $_.command -match "BOOST_ALL_NO_LIB" }).Count
    $missing = $total - $withMacro
    if ($missing -gt 0) {
        Write-Host "  [ERROR] $missing / $total compile commands missing BOOST_ALL_NO_LIB!" -ForegroundColor Red
        $commands | Where-Object { $_.command -notmatch "BOOST_ALL_NO_LIB" } |
            Select-Object -First 5 | ForEach-Object { Write-Host "    $($_.file)" -ForegroundColor Gray }
        Write-Host "  Build will likely fail with Boost auto-link errors." -ForegroundColor Red
        exit 1
    } else {
        Write-Host "  [OK] BOOST_ALL_NO_LIB in all $total compile commands" -ForegroundColor Green
    }
}

# ─── Build ───────────────────────────────────────────────────────────────────
Write-Host ""
Write-Host "[5] Building..." -ForegroundColor Yellow

# Pre-compile known difficult files first (MSVC 14.40+/Boost 1.89 compatibility)
# These files have had std::min ambiguity or boost::hash_value issues.
# Compiling them first gives fast feedback before the full ~2000 file build.
# Only .cpp files — hpp files are tested via their includers
$difficultFiles = @(
    "3rdparty/ORE/QuantExt/qle/math/differentialevolution_mt.cpp"
    "3rdparty/ORE/QuantExt/qle/models/lgmconvolutionsolver2.cpp"
    "3rdparty/ORE/QuantExt/qle/models/crossassetmodel.cpp"
    "3rdparty/ORE/OREAnalytics/orea/engine/saccrtradedata.cpp"
    "3rdparty/ORE/OREAnalytics/orea/cube/jaggedcube.cpp"
    "3rdparty/ORE/OREData/ored/marketdata/yieldcurve.cpp"
    "3rdparty/ORE/OREData/ored/utilities/fileio.cpp"
)

# Find obj targets for difficult files and compile them first
$objTargets = @()
foreach ($src in $difficultFiles) {
    $basename = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj = ninja -t targets all 2>$null | Select-String "$basename\.cpp\.obj" | Select-Object -First 1
    if ($obj) { $objTargets += ($obj -split ':')[0].Trim() }
}

if ($objTargets.Count -gt 0) {
    Write-Host "  Pre-compiling $($objTargets.Count) known difficult files..." -ForegroundColor Yellow
    foreach ($obj in $objTargets) {
        Write-Host "    $obj" -ForegroundColor Gray
    }
    & ninja $objTargets
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[FAILED] Difficult files failed to compile. Fix errors above before full build." -ForegroundColor Red
        exit 1
    }
    Write-Host "  [OK] Difficult files compile clean." -ForegroundColor Green
}

# Full build
& cmake --build . -j $env:NUMBER_OF_PROCESSORS
if ($LASTEXITCODE -ne 0) {
    Write-Host "[FAILED] Build failed." -ForegroundColor Red
    exit 1
}
Write-Host "[OK] Build succeeded." -ForegroundColor Green

# ─── Verify ──────────────────────────────────────────────────────────────────
Write-Host ""
$exePath = Join-Path $buildDir "ore-aadc.exe"
if (Test-Path $exePath) {
    $sz = [math]::Round((Get-Item $exePath).Length / 1MB, 1)
    Write-Host "  ore-aadc.exe: $sz MB" -ForegroundColor Green

    # Copy AADC DLL if dynamic
    $dllPattern = Join-Path $aadcRoot "lib\aadc-avx2-mt-vc*-x64-MD.dll"
    $dll = Get-ChildItem $dllPattern -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($dll) {
        Copy-Item $dll.FullName -Destination $buildDir -Force
        Write-Host "  Copied: $($dll.Name)" -ForegroundColor Green
    }

    $buildDlls = Get-ChildItem (Join-Path $buildDir "*.dll") -ErrorAction SilentlyContinue
    if ($buildDlls) {
        Write-Host "  Runtime DLLs: $($buildDlls.Name -join ', ')" -ForegroundColor Yellow
    } else {
        Write-Host "  No DLLs - fully static!" -ForegroundColor Green
    }
} else {
    Write-Host "  [ERROR] ore-aadc.exe not found" -ForegroundColor Red
    exit 1
}

Write-Host ""
Write-Host "=========================================================" -ForegroundColor Cyan
Write-Host "  Done. Run: cd testdata\berms && ..\..\build\ore-aadc.exe ore.xml" -ForegroundColor Cyan
Write-Host "=========================================================" -ForegroundColor Cyan
