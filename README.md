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
| Boost | ≥ 1.74 | header + libs (see notes below) |
| AADC SDK | 1.7.6+ | Matlogica's AAD compiler — ask your account manager |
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
AADC_ROOT=/path/to/aadc ./setup_and_build.sh
```

Configurable env vars:

| Var | Default | Purpose |
|-----|---------|---------|
| `AADC_ROOT` | (required) | AADC SDK root (`include/`, `lib/`) |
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
  -DAADC_ROOT=/path/to/aadc \
  -DBOOST_ROOT=/opt/boost \
  -DBUILD_ORE_PYTHON=ON

cmake --build build -j$(nproc)
```

For Windows builds see [BUILD_WINDOWS.md](BUILD_WINDOWS.md).

## Running

### CLI (`ore-aadc`)

Drop-in replacement for the ORE app — point it at any `ore.xml`:

```bash
export LD_LIBRARY_PATH=/path/to/aadc/lib:/opt/boost/lib:build
build/ore-aadc testdata/fx/ore.xml
# Output/npv.csv + Output/sensitivity.csv (or whatever ore.xml configures)
```

### Python

```bash
export LD_LIBRARY_PATH=/path/to/aadc/lib:/opt/boost/lib:build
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

## Test suite

```bash
LD_LIBRARY_PATH=/path/to/aadc/lib:/opt/boost/lib:build PYTHONPATH=build/python \
  python3 -m pytest python/test_ore_worker.py -v        # 46 tests
```

Benchmarks (1M FX trades + market-tick simulation):

```bash
LD_LIBRARY_PATH=/path/to/aadc/lib:/opt/boost/lib:build PYTHONPATH=build/python \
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
distribution channel and point `AADC_ROOT` at it.

## Issues / contributions

Open issues at https://github.com/matlogica/aadc-valuation-worker-ore/issues
or contact dmitri@matlogica.com.
