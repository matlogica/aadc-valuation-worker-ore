<#
.SYNOPSIS
    Quick AADC link test - builds in seconds, tests if AADC DLL links correctly.
.EXAMPLE
    .\build_test.ps1
    .\build_test.ps1 -BoostRoot C:\Users\adczx61\boost\boost_1_89_0
#>
param(
    [string]$BoostRoot = "",
    [string]$Toolset = ""
)

$ErrorActionPreference = "Stop"
$testDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$aadcRoot = Join-Path (Split-Path $testDir) "3rdparty\aadc"

# Find VS
$vsEditions = @("Professional", "Community", "Enterprise", "BuildTools")
$vsPaths = @("C:\Program Files\Microsoft Visual Studio\2022", "C:\Program Files (x86)\Microsoft Visual Studio\2022")
$vsRoot = $null
foreach ($base in $vsPaths) {
    foreach ($ed in $vsEditions) {
        if (Test-Path "$base\$ed\Common7\Tools\Microsoft.VisualStudio.DevShell.dll") {
            $vsRoot = "$base\$ed"; break
        }
    }
    if ($vsRoot) { break }
}

Import-Module "$vsRoot\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
$devArgs = "-arch=amd64"
if ($Toolset) { $devArgs += " -vcvars_ver=$Toolset" }
Enter-VsDevShell -VsInstallPath $vsRoot -SkipAutomaticLocation -DevCmdArguments $devArgs

$ninjaDir = "$vsRoot\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
if (Test-Path "$ninjaDir\ninja.exe") { $env:PATH = "$ninjaDir;$env:PATH" }

# Find Boost
if (-not $BoostRoot) {
    $found = Get-ChildItem "C:\dev\boost_*","C:\local\boost_*" -Directory -ErrorAction SilentlyContinue |
             Sort-Object Name -Descending | Select-Object -First 1
    if ($found) { $BoostRoot = $found.FullName }
}

Write-Host "AADC: $aadcRoot" -ForegroundColor Cyan
Write-Host "Boost: $BoostRoot" -ForegroundColor Cyan

# Build
$buildDir = Join-Path $testDir "build"
if (Test-Path $buildDir) { Remove-Item -Recurse -Force $buildDir }
New-Item -ItemType Directory $buildDir | Out-Null
Set-Location $buildDir

$cmakeArgs = @("..", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
    "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
    "-DAADC_ROOT=$aadcRoot",
    "-DBoost_ROOT=$BoostRoot",
    "-DBoost_USE_STATIC_LIBS=ON",
    "-DORE_PREVENT_BOOST_AUTO_LINKING=ON")

& cmake @cmakeArgs
if ($LASTEXITCODE -ne 0) { Write-Host "[FAILED] Configure" -ForegroundColor Red; exit 1 }

& cmake --build .
if ($LASTEXITCODE -ne 0) { Write-Host "[FAILED] Build" -ForegroundColor Red; exit 1 }

# Copy DLL and run
$dll = Get-ChildItem "$aadcRoot\lib\aadc-avx2-mt-vc*-x64-MD.dll" -ErrorAction SilentlyContinue | Select-Object -First 1
if ($dll) { Copy-Item $dll.FullName -Destination $buildDir }

Write-Host ""
Write-Host "Running test..." -ForegroundColor Yellow
& .\test_link.exe
if ($LASTEXITCODE -eq 0) {
    Write-Host "[OK] AADC link test passed!" -ForegroundColor Green
} else {
    Write-Host "[FAILED] Test returned $LASTEXITCODE" -ForegroundColor Red
}
