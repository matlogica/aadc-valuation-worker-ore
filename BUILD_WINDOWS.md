# Building AADC Valuation Worker ORE on Windows

## Prerequisites

- Visual Studio 2022 with C++ Desktop workload
- CMake 3.16+
- Boost 1.82+ pre-built for x64 (static libs)
- AADC SDK (headers + Windows libs, included in zip)

## Directory layout after unzip

```
aadc-ore-worker/
  CMakeLists.txt
  src/                          # ORE backend code
  tests/                        # Test files
  3rdparty/
    ORE/                        # ORE + QuantLib (AADC level2)
    aadc-valuation-worker/      # Core pricing engine
    eigen/                      # Eigen 3.4.0 (header-only)
  aadc/                         # AADC SDK (headers + Windows libs)
```

## Build steps

Open "x64 Native Tools Command Prompt for VS 2022" (or run `vcvarsall.bat x64`).

```cmd
cd aadc-ore-worker
mkdir build && cd build

cmake .. -G "Visual Studio 17 2022" -A x64 -T v143 ^
  -DAADC_ROOT=..\aadc ^
  -DBUILD_ORE_TESTS=OFF ^
  -DBUILD_ORE_PYTHON=OFF ^
  -DBoost_ROOT=C:\path\to\boost_1_82_0 ^
  -DBOOST_LIBRARYDIR=C:\path\to\boost_1_82_0\stage\lib ^
  -DBoost_USE_STATIC_LIBS=ON ^
  -DBoost_COMPILER=-vc143 ^
  -DBoost_ARCHITECTURE=-x64 ^
  -DORE_PREVENT_BOOST_AUTO_LINKING=ON

cmake --build . --config Release -j%NUMBER_OF_PROCESSORS%
```

### Toolset selection

Match `-T` and `-DBoost_COMPILER` to your Boost libraries:

| Boost libs named | Use `-T` | Use `-DBoost_COMPILER=` |
|------------------|----------|-------------------------|
| `*-vc143-*` | `v143` | `-vc143` |
| `*-vc142-*` | `v142` | `-vc142` |

### AADC library selection

CMake auto-detects the AADC library by searching for both vc143 and vc142 variants.
To force a specific version:

```cmd
-DAADC_LIB=..\aadc\lib\aadc-avx2-mt-vc143-x64-MD.lib
```

## Build output

- `build\Release\ore-aadc.exe` — Drop-in replacement for ORE, uses AADC AD instead of FD

## Running ore-aadc

Copy the AADC DLL next to the exe, then run:

```cmd
copy ..\aadc\lib\aadc-avx2-mt-vc143-x64-MD.dll build\Release\
cd T0Berms
..\build\Release\ore-aadc.exe ore.xml
```

Reads standard ORE config files, produces `npv.csv` + `sensitivity.csv`.

## AADC SDK

The zip includes the AADC SDK with:
- Headers from v1.7.6.17-dev (`aadc/include/`)
- Windows libs (`aadc/lib/`): vc142 and vc143 variants, MT and MD

## Troubleshooting

- **Boost not found**: Ensure `-DBoost_COMPILER` and `-DBoost_ARCHITECTURE` match your lib filenames (e.g. `libboost_filesystem-vc143-mt-x64-1_82.lib`)
- **AADC library not found**: Use absolute path for `-DAADC_ROOT` or set `-DAADC_LIB` explicitly
- **Link errors with Boost**: Set `ORE_PREVENT_BOOST_AUTO_LINKING=ON` and `Boost_USE_STATIC_LIBS=ON`
- **AADC DLL not found at runtime**: Copy `aadc-avx2-mt-vc143-x64-MD.dll` next to `ore-aadc.exe`
- **M_PI not found**: Already handled in CMakeLists.txt (`_USE_MATH_DEFINES`)

## Automated build

PowerShell scripts for automated builds:

```powershell
# Full build (extracts zip, configures, builds)
powershell -ExecutionPolicy Bypass -File C:\dev\BuildOREWindows.ps1

# Incremental build (after fixing source files)
powershell -ExecutionPolicy Bypass -File C:\dev\BuildOREWindowsIncremental.ps1
```
