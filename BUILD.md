# Building the ORE valuation worker

## 1. aadc-ng SDK

Build against the **generic `aadc-ng-sdk`** release, not the PyPI `aadc` wheel.
Only the SDK carries C++ headers:

| package | contains | usable for C++ |
|---|---|---|
| generic `aadc-ng-sdk` | `include/aadcNG/*.h`, `lib/libaadc-ng.so`, `share/aadcNG/cmake/aadcNGConfig.cmake` | **yes** |
| PyPI `aadc` wheel | Python module, runtime `.so`, `ng_capsule.h` only | **no** |

The wheel's single header is the capsule C API that other *Python* extensions
bind to (QuantLib-SWIG maps `Real` onto it). It is not the C++ surface.

```bash
../aadc-valuation-worker/GET-SDK.sh 2.3.0 ../aadc-ng-sdk
```

## 2. Configure

Four things must be set; three of them default wrong for this tree, which is why
they are written down rather than left as folklore.

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_PREFIX_PATH="$PWD/../aadc-ng-sdk;/opt/boost" \
  -DBOOST_ROOT=/opt/boost -DBoost_NO_SYSTEM_PATHS=ON \
  -DBUILD_ORE_PYTHON=ON
ninja -C build
```

* **Boost** — QuantLib requires >= 1.75. The system boost here is 1.74, so the
  configure fails with `Found unsuitable version "1.74.0"` unless pointed at
  `/opt/boost` (1.82). `Boost_NO_SYSTEM_PATHS=ON` stops it drifting back.
* **`BUILD_ORE_PYTHON` defaults OFF** — without it everything builds and the
  Python module silently is not produced.
* **aadc-ng** — with `CMAKE_PREFIX_PATH` pointing at the SDK, `find_package`
  resolves `aadcNG::aadc-ng`; no include or lib path needs setting. A source
  checkout works too via `-DAADC_NG_ROOT=/path/to/aadc-ng`.

Note the variable naming differs between repos: this tree uses `AADC_NG_ROOT`,
the base worker uses `AADCNG_ROOT`. `CMAKE_PREFIX_PATH` avoids both.

## 3. Run

```bash
export LD_LIBRARY_PATH=$PWD/../aadc-ng-sdk/lib:/opt/boost/lib:$PWD/build:\
$PWD/build/3rdparty/ORE/QuantLib/ql:$PWD/build/3rdparty/ORE/QuantExt/qle:\
$PWD/build/3rdparty/ORE/OREData/ored:$PWD/build/3rdparty/ORE/OREAnalytics/orea
unset AADC_FD_CHECK          # arms print marks; forces the interpreter

PYTHONPATH=$PWD/build/python python3 -m pytest python/ -q     # 83 tests
```

`AADC_FD_CHECK` must stay unset outside a deliberate finite-difference check: it
emits an event per input per replay and disables compiled-kernel dispatch for the
whole tape.
