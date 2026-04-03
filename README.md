# AADC Valuation Worker — ORE Backend

ORE/QuantLib backend for the AADC Valuation Worker. Computes T0 NPV and sensitivities using Matlogica's AADC (AAD Compiler) reverse-mode AD instead of finite differences. Drop-in replacement for ORE sensitivity analysis — same config files, same output format, 18x faster on Bermudan swaptions.

## Quick start

```bash
# Build (Linux)
git clone --recursive <repo-url>
cd aadc-valuation-worker-ore
mkdir build && cd build
cmake .. -DAADC_ROOT=<aadc-sdk> -DBUILD_ORE_TESTS=ON
make -j$(nproc)

# Run ore-aadc
cd ../testdata/berms
LD_LIBRARY_PATH=<aadc>/lib:<boost>/lib ../../build/ore-aadc configs/ore.xml
# Output: Output/npv.csv + Output/sensitivity.csv
```

For Windows builds see [BUILD_WINDOWS.md](BUILD_WINDOWS.md).

## Structure

```
src/                          ORE backend: OREConfig, OREKernelRecorder, AADCPricingWorker
src/ore_aadc_app.cpp          ore-aadc CLI application
3rdparty/ORE/                 ORE + QuantLib (AADC level2 submodule)
3rdparty/aadc-valuation-worker/  Core AADC engine (submodule)
3rdparty/eigen/               Eigen 3.4.0 (header-only submodule)
tests/                        C++ test suites (Boost.Test)
testdata/                     Test runner and test data
  run_tests.py                Python test runner (ore-aadc vs vanilla ORE)
  berms/configs/              ORE configs (DBP, mixed, alpha, berms, par)
  berms/input/                Market data, portfolios, sensitivity configs
  simplefx/                   FX test case
T0Berms/                      Legacy test data (used by C++ tests)
```

## Testing

### Python test runner (ore-aadc vs vanilla ORE)

```bash
python3 testdata/run_tests.py \
  --ore-native <vanilla-ore-binary> \
  --ore-aadc build/ore-aadc \
  --configs dbp,dbp-multi,mixed,alpha,berms
```

Compares NPVs and sensitivities by factor type (Rate/Vol/FX). Reports mismatches, speedup, and pass/fail verdict.

### C++ test suites

```bash
cd build
LD_LIBRARY_PATH=<aadc>/lib ./tests/aadc-valuation-ore-test-suite --log_level=message
```

Key suites: `SwaptionVolProbeSuite`, `LgmSingleAlphaSuite`, `AADCPricingWorkerBermsSuite`, `SensitivityFrameworkSuite`, `QuantExtTestSuite/AADCBermudanTest`.

## Validated results

| Portfolio | Rate | Vol | FX | Speedup |
|-----------|------|-----|-----|---------|
| Discount Bond Probe | 2/2 | — | — | 1x |
| DBP Multi-currency | 8/8 | — | 2/2 | 1x |
| European Swaptions | 32/33 | 4/4 | 4/4 | 1x |
| LGM Alpha Probe | 11/15 | 8/8 | 1/1 | 19x |
| Bermudans + Probes | 45/49 | 67/67 | 2/2 | 18x |

All vol and FX sensitivities match vanilla ORE FD. Rate mismatches are on far calibration-chain nodes (confirmed as ORE FD truncation error via bump-size convergence analysis).
