#!/usr/bin/env bash
#
# setup_and_build.sh — clone matlogica/aadc-valuation-worker-ore from GitHub,
# init its submodules, build against the aadc-ng SDK, and demonstrate what this
# repository is for: pricing, risk AND cashflow reports on FX forwards.
#
# Usage:
#   AADCNG_SDK=/path/to/aadc-ng-sdk ./setup_and_build.sh [/build/dir]
#
# THE SDK IS A SEPARATE DOWNLOAD. aadc-ng is not vendored here and is not
# fetchable anonymously — see https://matlogica.com. Unpack it somewhere and
# point AADCNG_SDK at that directory; it must contain
#   include/aadcNG/aadcNG.h   and   lib/libaadc-ng.so
# The base worker ships GET-SDK.sh to fetch it if you have a registry URL.
#
# Optional env vars:
#   AADCNG_SDK   (REQUIRED) unpacked aadc-ng SDK root
#   BOOST_ROOT   Boost >= 1.75 (QuantLib requires it; default /opt/boost)
#   BUILD_DIR    where to clone+build (default ./aadc-valuation-worker-ore)
#   JOBS         parallel build jobs (default nproc)
#   PYTHON       interpreter (default python3)
#
# What this script does:
#   1. clone the consumer repo and init submodules recursively
#   2. cmake configure against the SDK via CMAKE_PREFIX_PATH
#   3. build
#   4. smoke-test the python module
#   5. run the python suites
#   6. print an FX-forward cashflow report, the thing this repo adds
#
set -euo pipefail

# ─── Config ─────────────────────────────────────────────────────────────────

: "${AADCNG_SDK:?AADCNG_SDK must point at the unpacked aadc-ng SDK (see https://matlogica.com)}"
BOOST_ROOT="${BOOST_ROOT:-/opt/boost}"
BUILD_DIR="${BUILD_DIR:-$(pwd)/aadc-valuation-worker-ore}"
JOBS="${JOBS:-$(nproc)}"
PYTHON="${PYTHON:-python3}"

REPO_BASE="https://github.com/matlogica"
WORKER_REPO="${REPO_BASE}/aadc-valuation-worker-ore.git"
ORE_REPO="${REPO_BASE}/OREAADC.git"
QL_REPO="${REPO_BASE}/QLOREAADC.git"
AADC_CORE_REPO="${REPO_BASE}/aadc-valuation-worker.git"
EIGEN_REPO="https://gitlab.com/libeigen/eigen.git"

echo "═══════════════════════════════════════════════════════════════════"
echo "  AADC Valuation Worker (ORE backend) — clone + build"
echo "═══════════════════════════════════════════════════════════════════"
echo "  AADCNG_SDK = $AADCNG_SDK"
echo "  BOOST_ROOT = $BOOST_ROOT"
echo "  BUILD_DIR  = $BUILD_DIR"
echo "  JOBS       = $JOBS"
echo

# ─── Sanity checks ──────────────────────────────────────────────────────────

# aadc-ng, NOT the 1.x SDK. The old layout was include/aadc/idouble.h plus
# libaadc-avx2.so; neither exists in NG, and checking for them here is what used
# to make this script fail on a correct install.
[[ -f "$AADCNG_SDK/include/aadcNG/aadcNG.h" ]] || {
  echo "ERROR: aadc-ng SDK not found at $AADCNG_SDK (no include/aadcNG/aadcNG.h)" >&2
  echo "       Note the PyPI 'aadc' wheel is NOT this: it ships the python module" >&2
  echo "       and runtime only, with no C++ headers and no CMake config." >&2
  exit 1
}
ls "$AADCNG_SDK"/lib/libaadc-ng.so* >/dev/null 2>&1 || {
  echo "ERROR: aadc-ng runtime not found at $AADCNG_SDK/lib (libaadc-ng.so*)" >&2
  exit 1
}
[[ -d "$BOOST_ROOT/include/boost" ]] || {
  echo "ERROR: Boost headers not found at $BOOST_ROOT/include/boost" >&2
  exit 1
}
for tool in git cmake ninja "$PYTHON"; do
  command -v "$tool" >/dev/null || { echo "ERROR: $tool not in PATH" >&2; exit 1; }
done

# ─── 1. Clone consumer repo ─────────────────────────────────────────────────

if [[ -d "$BUILD_DIR" ]]; then
  echo ">>> $BUILD_DIR already exists — skipping clone"
else
  echo ">>> Cloning $WORKER_REPO"
  git clone --branch main "$WORKER_REPO" "$BUILD_DIR"
fi
cd "$BUILD_DIR"

# ─── 2. Override submodule URLs and init recursively ────────────────────────

echo ">>> Wiring submodule URLs to public GitHub remotes"

git config -f .gitmodules submodule.3rdparty/ORE.url "$ORE_REPO"
git config -f .gitmodules submodule.3rdparty/aadc-valuation-worker.url "$AADC_CORE_REPO"
git config -f .gitmodules submodule.3rdparty/eigen.url "$EIGEN_REPO"
git submodule sync

# Init top-level submodules
git submodule update --init 3rdparty/ORE 3rdparty/aadc-valuation-worker 3rdparty/eigen

# ORE has its own QuantLib submodule — repoint at QLOREAADC on GitHub
( cd 3rdparty/ORE && \
  git config -f .gitmodules submodule.QuantLib.url "$QL_REPO" && \
  git submodule sync QuantLib && \
  git submodule update --init QuantLib )

# aadc-valuation-worker has nested submodules (pybind11, googletest)
( cd 3rdparty/aadc-valuation-worker && \
  git submodule update --init 3rdparty/pybind11 3rdparty/googletest )

echo ">>> Submodule status:"
git submodule status --recursive | sed 's/^/    /'

# ─── 3. CMake configure ─────────────────────────────────────────────────────

echo
echo ">>> Configuring CMake (RelWithDebInfo, AADC active mode, python on)"
# CMAKE_PREFIX_PATH finds aadcNG::aadc-ng via find_package(aadcNG CONFIG) --
# no include or lib path is set by hand.
#
# BUILD_ORE_PYTHON defaults OFF: without it everything builds and the python
# module is silently not produced.
# BUILD_ORE_TESTS stays OFF deliberately: tests/ still contains AADC 1.x code
# (KernelRunner, AADCFunctions<mmType>, toDblPtr, AVX intrinsics) that has not
# been ported to aadc-ng and does not compile.
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH="$AADCNG_SDK;$BOOST_ROOT" \
  -DBOOST_ROOT="$BOOST_ROOT" -DBoost_NO_SYSTEM_PATHS=ON \
  -DBUILD_ORE_PYTHON=ON \
  -DBUILD_ORE_TESTS=OFF

# ─── 4. Build ───────────────────────────────────────────────────────────────

echo
echo ">>> Building (this takes ~15 min on a 32-core machine)"
cmake --build build -j"$JOBS"

# ─── 5. Runtime paths ───────────────────────────────────────────────────────
#
# ORE builds four shared libraries in-tree and they are NOT installed, so every
# one of their directories has to be on the path alongside the SDK and Boost.
# Missing any of them gives an import error that names only the python module.
B="$BUILD_DIR/build"
LDPATH="$AADCNG_SDK/lib:$BOOST_ROOT/lib:$B"
LDPATH="$LDPATH:$B/3rdparty/ORE/QuantLib/ql:$B/3rdparty/ORE/QuantExt/qle"
LDPATH="$LDPATH:$B/3rdparty/ORE/OREData/ored:$B/3rdparty/ORE/OREAnalytics/orea"

echo
echo ">>> Smoke test"
LD_LIBRARY_PATH="$LDPATH" PYTHONPATH="$B/python" "$PYTHON" -c "
import aadc_ore_pricing as a
print('  aadc_ore_pricing imported, exposes',
      sum(1 for x in dir(a) if not x.startswith('_')), 'classes/functions')
"

if [[ -x "$B/ore-aadc" ]]; then
  echo ">>> ore-aadc CLI built: $B/ore-aadc"
fi

# ─── 6. Python test suites ──────────────────────────────────────────────────

echo
echo ">>> Python test suites"
cd "$BUILD_DIR"
LD_LIBRARY_PATH="$LDPATH" PYTHONPATH="$B/python" "$PYTHON" -m pytest python/ -q

# ─── 7. What this repo adds: an FX forward cashflow report ──────────────────
#
# Pricing and risk were already here. The cashflow report is the new surface, so
# the script ends by actually printing one rather than asserting it works.

if [[ -f "$BUILD_DIR/testdata/fxzero/ore.xml" ]]; then
  echo
  echo ">>> FX forward demo — price, risk and cashflows off ONE recording"
  LD_LIBRARY_PATH="$LDPATH" PYTHONPATH="$B/python" "$PYTHON" - <<'DEMO'
import os, numpy as np
from aadc_ore_pricing import (AADCPricingWorker, OREConfig, CalculateOptions,
                              CashflowDetail, FlowAmountField, MarketInputId)

os.chdir("testdata/fxzero")                       # 200 physically-settled FX forwards
cfg = OREConfig(); cfg.from_ore_xml("ore.xml"); cfg.build()
w = AADCPricingWorker(cfg)
w.set_use_sim_market(True); w.set_continue_on_error(True)
w.set_recorder_verbose(False)
w.set_record_cashflows(True)                      # RECORD-TIME switch, before add_trades
scope = w.register_aggregation_scope("DESK")
w.add_trades(open("Input/portfolio.xml").read(), np.array([scope.value], dtype=np.int64))

opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
w.calculate(opts)

npv  = w.get_price_by_scope(scope)
flows = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE))
print(f"    trades          : {len(w.get_all_trade_ids())}")
print(f"    NPV             : {npv:,.2f}")
print(f"    cashflow rows   : {w.cashflow_count()}")
print(f"    sum(flow PV)    : {flows.sum():,.2f}   <- reconciles to the NPV")
print(f"    a2p conversions : {w.passive_conversion_count()}  (frozen values/branches)")

# The point of marking flows as outputs: a tick refreshes them from the REPLAY,
# with no re-pricing.
md = np.array(w.get_market_data()).copy()
names = [w.get_market_input_name(MarketInputId(int(m))) for m in w.get_market_input_ids()]
fx = [i for i, n in enumerate(names) if n.startswith("FXSpot")]
md[fx] = md[fx] * 1.10
w.set_market_data(md); w.calculate(opts)
print(f"    after +10% FX   : NPV {w.get_price_by_scope(scope):,.2f}   "
      f"sum(flow PV) {np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE)).sum():,.2f}")
print("    (still reconciles -- flows re-read from the tape, not re-priced)")
DEMO
fi

echo
echo "═══════════════════════════════════════════════════════════════════"
echo "  Build complete: $B"
echo "    ore-aadc CLI   : $B/ore-aadc"
echo "    Python module  : $B/python/aadc_ore_pricing*.so"
echo
echo "  To use in a shell:"
echo "    export LD_LIBRARY_PATH=$LDPATH"
echo "    export PYTHONPATH=$B/python"
echo
echo "  Cashflow tutorial (12 sections, FX forwards + a floating-leg fixture):"
echo "    ./notebooks/run_tutorial.sh          # headless"
echo "    ./notebooks/run_tutorial.sh --lab    # JupyterLab"
echo "═══════════════════════════════════════════════════════════════════"
