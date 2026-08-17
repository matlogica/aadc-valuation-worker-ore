# AADC Valuation Worker — ORE Backend

ORE/QuantLib backend for the AADC Valuation Worker. Computes T0 NPV and
sensitivities using Matlogica's AADC (AAD Compiler) reverse-mode AD instead
of finite differences. Drop-in replacement for ORE sensitivity analysis —
same config files, same output format, 18× faster on Bermudan swaptions.

The repository ships:
- **`ore-aadc`** — CLI drop-in for the stock ORE app (reads `ore.xml`, writes
  `npv.csv` + `sensitivity.csv` in identical format).
- **`aadc_ore_pricing`** — Python module (pybind11) wrapping
  `AADCPricingWorker` for live trade-add / market-tick / repricing flows.
- ORE + QuantLib as AADC-converted submodules ([OREAADC](https://github.com/matlogica/OREAADC),
  [QLOREAADC](https://github.com/matlogica/QLOREAADC)).

## Prerequisites

| Dependency | Version | Notes |
|------------|---------|-------|
| Linux | x86-64 with AVX2 | tested on Debian 12, Ubuntu 22.04 |
| g++ | ≥ 12 | C++20 |
| CMake | ≥ 3.20 | |
| Ninja | any | |
| Python | ≥ 3.8 | only for the python bindings |
| Boost | ≥ 1.75 | header + libs; QuantLib requires 1.75+ (see notes below) |
| aadc-ng SDK | 2.3.0+ | **separate download**, not vendored — see <https://matlogica.com> |
| git | ≥ 2.24 | |

**Boost note.** Some distributions ship `boost_chrono` with a broken RPATH
that breaks the link step. If you hit `libboost_chrono.so.1.72.0 => not
found`, point `BOOST_ROOT` at a working build (e.g. `/opt/boost`).

## Quick start (Linux)

The fastest path is the bundled bootstrap script — it clones the repo and
all submodules from the public GitHub remotes, configures CMake and runs
the build:

```bash
curl -O https://raw.githubusercontent.com/matlogica/aadc-valuation-worker-ore/main/setup_and_build.sh
chmod +x setup_and_build.sh
AADCNG_SDK=/path/to/aadc-ng-sdk ./setup_and_build.sh
```

Configurable env vars:

| Var | Default | Purpose |
|-----|---------|---------|
| `AADCNG_SDK` | (required) | unpacked aadc-ng SDK (`include/aadcNG/`, `lib/libaadc-ng.so`) |
| `BOOST_ROOT` | `/opt/boost` | Boost install prefix |
| `BUILD_DIR` | `./aadc-valuation-worker-ore` | clone + build location |
| `JOBS` | `$(nproc)` | parallel compile jobs |
| `PYTHON` | `python3` | python interpreter |

Build outputs land in `$BUILD_DIR/build/`:
- `ore-aadc` — CLI binary
- `python/aadc_ore_pricing.cpython-*.so` — python module
- `libaadc_valuation_ore.so` — shared library

## Manual build

```bash
git clone --recursive https://github.com/matlogica/aadc-valuation-worker-ore.git
cd aadc-valuation-worker-ore

cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH="/path/to/aadc-ng-sdk;/opt/boost" \
  -DBOOST_ROOT=/opt/boost \
  -DBUILD_ORE_PYTHON=ON

cmake --build build -j$(nproc)
```

For Windows builds see [BUILD_WINDOWS.md](BUILD_WINDOWS.md).

## Running

### CLI (`ore-aadc`)

Drop-in replacement for the ORE app — point it at any `ore.xml`:

```bash
# ORE builds four shared libraries in-tree and does not install them, so each
# directory must be on the path alongside the SDK and Boost.
export LD_LIBRARY_PATH=/path/to/aadc-ng-sdk/lib:/opt/boost/lib:build:\
build/3rdparty/ORE/QuantLib/ql:build/3rdparty/ORE/QuantExt/qle:\
build/3rdparty/ORE/OREData/ored:build/3rdparty/ORE/OREAnalytics/orea
build/ore-aadc testdata/fx/ore.xml
# Output/npv.csv + Output/sensitivity.csv (or whatever ore.xml configures)
```

### Python

```bash
# ORE builds four shared libraries in-tree and does not install them, so each
# directory must be on the path alongside the SDK and Boost.
export LD_LIBRARY_PATH=/path/to/aadc-ng-sdk/lib:/opt/boost/lib:build:\
build/3rdparty/ORE/QuantLib/ql:build/3rdparty/ORE/QuantExt/qle:\
build/3rdparty/ORE/OREData/ored:build/3rdparty/ORE/OREAnalytics/orea
export PYTHONPATH=build/python
python3
>>> import aadc_ore_pricing as a
>>> cfg = a.OREConfig(); cfg.from_ore_xml("testdata/fx/ore.xml"); cfg.build()
>>> w = a.AADCPricingWorker(cfg)
>>> ids = w.add_trades(open("testdata/fx/Input/portfolio.xml").read())
>>> opts = a.CalculateOptions(); opts.compute_risk = True
>>> w.calculate(opts)
>>> for tid in ids: print(w.get_price(tid))
```

## Cashflow reports

Alongside NPV and sensitivities, the worker produces a **cashflow report off the
same recording** — no second pricing pass. Flow amounts are marked as AADC
outputs, so a market tick re-reads them from the tape replay rather than
re-pricing the trade. They are deliberately **not differentiated**: the reverse
pass never seeds a flow output, so reverse cost is unchanged and there are no
per-flow sensitivities.

```python
import numpy as np
from aadc_ore_pricing import (AADCPricingWorker, OREConfig, CalculateOptions,
                              CashflowDetail, FlowAmountField)

cfg = OREConfig(); cfg.from_ore_xml("ore.xml"); cfg.build()
w = AADCPricingWorker(cfg)
w.set_use_sim_market(True)
w.set_recorder_verbose(False)         # else the recorder prints one line per trade
w.set_record_cashflows(True)          # RECORD-TIME: before add_trades()

scope = w.register_aggregation_scope("DESK")
w.add_trades(open("Input/portfolio.xml").read(), np.array([scope.value], dtype=np.int64))

opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
w.calculate(opts)

npv   = w.get_price_by_scope(scope)
flows = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE))
assert abs(flows.sum() - npv) < 1e-6   # the report reconciles to the price
```

Measured on `testdata/fxzero` — 200 physically-settled FX forwards:

| | |
|---|---|
| NPV | 19,205,230.66 |
| cashflow rows | 400 |
| `sum(flow PV base)` | 19,205,230.66 |
| after a +10% FX move | both move together, still reconciling |

`CashflowDetail` selects the cost: `SCOPE_ONLY` is the fast path (aggregates
only, no per-flow vector allocated); `PER_FLOW` adds trade-level drill-down.
Aggregation keys on `(scope, flowType, currency, payDate)`, **gross** on cash —
split into inflow/outflow at the row, so re-bucketing cannot net a +100M against
a −100M and hide the settlement requirement — and **net** on value.

### FX forwards: which amounts are live

| product | amount | why |
|---|---|---|
| physically settled | constant | the amount *is* the contractual notional |
| cash settled (NDF) | live | `notional / fx`, and `fx` comes off the curves and FX spot |

Both reconcile, at t0 and after a tick. `testdata/fxcash` covers the NDF branch;
`testdata/irswap` adds a floating leg (fixed vs projected coupons) if you want a
non-FX contrast.

### Tutorial

```bash
./notebooks/run_tutorial.sh          # headless, 12 sections
./notebooks/run_tutorial.sh --lab    # JupyterLab on :8701
```

### Checking the tape is honest

```python
w.passive_conversion_count()      # 0 == nothing live was pinned
w.passive_conversion_locations()  # file:line:col, kind, count — where, if not
```

A frozen amount reconciles at t0 and drifts on later ticks; a frozen branch
replays the recorded path under a bumped market, so the sensitivity is wrong
while every value still looks plausible. Neither raises, which is why this is
worth asserting. `fxzero` reports exactly one known site — an `AAD_BRANCH` on the
ISDA AANA/GRID notional alignment, documented at the call site; it selects report
metadata only and never a cashflow field.

## Test suite

```bash
LD_LIBRARY_PATH=$LDPATH PYTHONPATH=build/python python3 -m pytest python/ -q   # 83 tests
```

| file | covers |
|------|--------|
| `test_ore_worker.py` | trades, market data, NPV, sensitivities |
| `test_cashflows.py` | the cashflow API on `fxzero` (FX forwards) |
| `test_cashflows_fxcash.py` | cash-settled NDFs — the live-amount branch |
| `test_cashflows_float.py` | a floating leg, as a non-FX contrast |

`BUILD_ORE_TESTS` stays **OFF**. The C++ tree under `tests/` still contains
AADC 1.x code (`KernelRunner`, `AADCFunctions<mmType>`, `toDblPtr`, AVX
intrinsics) that has not been ported to aadc-ng and does not compile.

Benchmarks (1M FX trades + market-tick simulation):

```bash
LD_LIBRARY_PATH=$LDPATH PYTHONPATH=build/python \
  python3 -m pytest python/benchmark_ore_worker.py -v -s
# Tunable via BENCH_NUM_TRADES / BENCH_BATCH_SIZE / BENCH_NUM_TICKS env vars.
```

Reference numbers on a 32-core machine with the stripped FX market in
`testdata/fx/`:

| Workload | Result |
|----------|--------|
| Bulk add 1,000,000 FX trades (50K-batches) | 286 s · 3,500 trades/s |
| Market tick re-pricing (100K trades, 20 ticks) | 80 ms / tick mean · 1.26M trade-revaluations/s |
| Single-trade incremental add (after 100K) | 180 ms each (kernel record cost) |

## Repository layout

```
src/                           ORE backend: OREConfig, OREKernelRecorder,
                               AADCPricingWorker, OREParConverter
src/ore_aadc_app.cpp           ore-aadc CLI
3rdparty/ORE/                  AADC-enabled ORE (matlogica/OREAADC)
3rdparty/ORE/QuantLib/         AADC-enabled QL  (matlogica/QLOREAADC)
3rdparty/aadc-valuation-worker AADC core engine (matlogica/aadc-valuation-worker)
3rdparty/eigen/                Eigen 3.4.0
python/                        pybind11 module + tests + benchmark
testdata/fx/                   Stripped FX-only ORE config (5 OIS curves +
                               6 FX spots) used by tests and benchmarks
```

## Validated results vs vanilla ORE

| Portfolio | Rate | Vol | FX | AD speedup vs FD |
|-----------|------|-----|-----|------------------|
| Discount Bond Probe | 2/2 | — | — | 1× |
| DBP Multi-currency | 8/8 | — | 2/2 | 1× |
| European Swaptions | 32/33 | 4/4 | 4/4 | 1× |
| LGM Alpha Probe | 11/15 | 8/8 | 1/1 | 19× |
| Bermudans + Probes | 45/49 | 67/67 | 2/2 | 18× |

All vol and FX sensitivities match vanilla ORE FD. Rate mismatches are on
far calibration-chain nodes — confirmed as ORE FD truncation error via
bump-size convergence analysis.

## License

This project is BSD-3-Clause (see [LICENSE](LICENSE)). The bundled AADC
submodule depends on the **Matlogica AADC SDK** which is shipped under a
separate commercial / evaluation license; install it through your usual
distribution channel and point `AADCNG_SDK` at it.

## Issues / contributions

Open issues at https://github.com/matlogica/aadc-valuation-worker-ore/issues
or contact dmitri@matlogica.com.
