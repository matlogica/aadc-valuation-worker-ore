#!/usr/bin/env bash
#
# setup_and_build.sh — clone matlogica/aadc-valuation-worker-ore from GitHub,
# wire all submodules to their public GitHub remotes, and build with AADC.
#
# Usage:
#   AADC_ROOT=/path/to/aadc ./setup_and_build.sh [/install/dir]
#
# Optional env vars:
#   AADC_ROOT     (REQUIRED) root of AADC SDK (must contain include/ and lib/)
#   BOOST_ROOT    Boost ≥1.74 with header + libs (default: /opt/boost)
#   BUILD_DIR     where to clone+build (default: ./aadc-valuation-worker-ore)
#   JOBS          parallel build jobs (default: $(nproc))
#   PYTHON        python interpreter (default: python3)
#
# Tested on Debian/Ubuntu with g++ ≥12, cmake ≥3.20, ninja, python3.11.
#
# What this script does:
#   1. git clone matlogica/aadc-valuation-worker-ore (main branch)
#   2. Override submodule URLs to github.com (in case .gitmodules still points
#      at internal forgejo) and init recursively
#   3. cmake configure with AADC + python bindings
#   4. ninja build
#   5. Smoke-test: import the python module + run ore-aadc --help

set -euo pipefail

# ─── Config ─────────────────────────────────────────────────────────────────

: "${AADC_ROOT:?AADC_ROOT must be set to your AADC SDK root}"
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
echo "  AADC_ROOT  = $AADC_ROOT"
echo "  BOOST_ROOT = $BOOST_ROOT"
echo "  BUILD_DIR  = $BUILD_DIR"
echo "  JOBS       = $JOBS"
echo

# ─── Sanity checks ──────────────────────────────────────────────────────────

[[ -f "$AADC_ROOT/include/aadc/idouble.h" ]] || {
  echo "ERROR: AADC SDK not found at $AADC_ROOT (no include/aadc/idouble.h)" >&2
  exit 1
}
ls "$AADC_ROOT"/lib/libaadc-avx2.so* >/dev/null 2>&1 || {
  echo "ERROR: AADC runtime not found at $AADC_ROOT/lib (libaadc-avx2.so*)" >&2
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
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DAADC_ROOT="$AADC_ROOT" \
  -DBOOST_ROOT="$BOOST_ROOT" \
  -DBUILD_ORE_PYTHON=ON \
  -DBUILD_ORE_TESTS=OFF

# ─── 4. Build ───────────────────────────────────────────────────────────────

echo
echo ">>> Building (this takes ~15 min on a 32-core machine)"
cmake --build build -j"$JOBS"

# ─── 5. Smoke test ──────────────────────────────────────────────────────────

echo
echo ">>> Smoke test"
LD_LIBRARY_PATH="$AADC_ROOT/lib:$BOOST_ROOT/lib:$BUILD_DIR/build" \
PYTHONPATH="$BUILD_DIR/build/python" \
  "$PYTHON" -c "
import aadc_ore_pricing as a
print('  aadc_ore_pricing imported, exposes',
      sum(1 for x in dir(a) if not x.startswith('_')), 'classes/functions')
"

if [[ -x "$BUILD_DIR/build/ore-aadc" ]]; then
  echo
  echo ">>> ore-aadc binary built:"
  file "$BUILD_DIR/build/ore-aadc" | sed 's/^/    /'
fi

# ─── Run python tests if test data is present ──────────────────────────────

if [[ -f "$BUILD_DIR/testdata/fx/ore.xml" ]]; then
  echo
  echo ">>> Running python test suite (46 tests)"
  cd "$BUILD_DIR" && \
  LD_LIBRARY_PATH="$AADC_ROOT/lib:$BOOST_ROOT/lib:build" \
  PYTHONPATH="build/python" \
    "$PYTHON" -m pytest python/test_ore_worker.py -q
fi

echo
echo "═══════════════════════════════════════════════════════════════════"
echo "  Build complete: $BUILD_DIR/build"
echo "  - ore-aadc CLI:        $BUILD_DIR/build/ore-aadc"
echo "  - Python module:       $BUILD_DIR/build/python/aadc_ore_pricing*.so"
echo
echo "  To use in a shell:"
echo "    export LD_LIBRARY_PATH=$AADC_ROOT/lib:$BOOST_ROOT/lib:$BUILD_DIR/build"
echo "    export PYTHONPATH=$BUILD_DIR/build/python"
echo "═══════════════════════════════════════════════════════════════════"
