# Building AADC Valuation Worker ORE on Windows

## Prerequisites

- Visual Studio 2022 (Community or Build Tools) with C++ Desktop workload
- CMake 3.16+
- Ninja (recommended, bundled with VS or install via `choco install ninja`)
- Boost 1.82+ pre-built for x64 (static libs)
- AADC SDK (headers + Windows `.lib`/`.dll`)

## Build steps

Open "x64 Native Tools Command Prompt for VS 2022" (or use PowerShell with VsDevShell).

### Option A: Ninja (recommended — parallel, fast)

```cmd
cd aadc-valuation-worker-ore
mkdir build && cd build

cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl ^
  -DAADC_ROOT=C:\path\to\aadc ^
  -DBUILD_ORE_TESTS=OFF ^
  -DBUILD_ORE_PYTHON=OFF ^
  -DBoost_ROOT=C:\path\to\boost_1_82_0 ^
  -DBOOST_LIBRARYDIR=C:\path\to\boost_1_82_0\stage\lib ^
  -DBoost_USE_STATIC_LIBS=ON ^
  -DBoost_COMPILER=-vc144 ^
  -DBoost_ARCHITECTURE=-x64 ^
  -DORE_PREVENT_BOOST_AUTO_LINKING=ON

cmake --build . -j%NUMBER_OF_PROCESSORS%
```

Output: `build\ore-aadc.exe`

### Option B: Visual Studio generator

```cmd
cmake .. -G "Visual Studio 17 2022" -A x64 -T v143 ^
  -DAADC_ROOT=C:\path\to\aadc ^
  -DBUILD_ORE_TESTS=OFF -DBUILD_ORE_PYTHON=OFF ^
  -DBoost_ROOT=C:\path\to\boost_1_82_0 ^
  -DBOOST_LIBRARYDIR=C:\path\to\boost_1_82_0\stage\lib ^
  -DBoost_USE_STATIC_LIBS=ON ^
  -DBoost_COMPILER=-vc143 -DBoost_ARCHITECTURE=-x64 ^
  -DORE_PREVENT_BOOST_AUTO_LINKING=ON

cmake --build . --config Release -- /m
```

Output: `build\Release\ore-aadc.exe`

### Toolset and Boost matching

Match `Boost_COMPILER` to your Boost library filenames:

| Boost libs named | `-DBoost_COMPILER=` |
|------------------|---------------------|
| `*-vc144-*` | `-vc144` |
| `*-vc143-*` | `-vc143` |
| `*-vc142-*` | `-vc142` |

## Running ore-aadc

Copy the AADC DLL next to the exe, then run from the test data directory:

```cmd
copy C:\path\to\aadc\lib\aadc-avx2-mt-vc144-x64-MD.dll build\
cd testdata\berms
..\..\build\ore-aadc.exe ore.xml
```

Produces `Output\npv.csv` + `Output\sensitivity.csv`.

## Running the test suite

```cmd
cd aadc-valuation-worker-ore
python testdata\run_tests.py --ore-aadc build\ore-aadc.exe --configs dbp,mixed,alpha,berms
```

## AADC library selection

CMake auto-detects the AADC library by searching for vc143, vc142, and vc144 variants.
To force a specific version:

```cmd
-DAADC_LIB=C:\path\to\aadc\lib\aadc-avx2-mt-vc144-x64-MD.lib
```

## Troubleshooting

- **Boost not found**: Ensure `-DBoost_COMPILER` and `-DBoost_ARCHITECTURE` match your lib filenames
- **AADC library not found**: Use absolute path for `-DAADC_ROOT` or set `-DAADC_LIB` explicitly
- **Link errors with Boost**: Set `ORE_PREVENT_BOOST_AUTO_LINKING=ON` and `Boost_USE_STATIC_LIBS=ON`
- **AADC DLL not found at runtime**: Copy the matching `.dll` next to `ore-aadc.exe`
- **Ninja not found**: Add VS Ninja to PATH: `set PATH=%PATH%;C:\Program Files\...\CMake\Ninja`
