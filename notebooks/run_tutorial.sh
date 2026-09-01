#!/usr/bin/env bash
# Run the ORE cashflow tutorial notebook.
#
#   ./run_tutorial.sh              headless, streams output   (no jupyter needed)
#   ./run_tutorial.sh --save       ... and write cashflow_tutorial-run.ipynb
#   ./run_tutorial.sh --lab [PORT] JupyterLab on 0.0.0.0:PORT (default 8701)
#   ./run_tutorial.sh --setup      create the venv only
#
# WHY A LAUNCHER: aadc_ore_pricing is a COMPILED extension and the dynamic
# loader reads LD_LIBRARY_PATH when the process STARTS. A notebook cannot fix it
# from inside -- by then the import has already failed. So the Jupyter server has
# to be started with it already exported, which is what --lab does.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"   # .../upstream/notebooks
ROOT="$(cd "${HERE}/.." && pwd)"                       # .../upstream
# Which notebook, and which build tree. Both were hardcoded; a client with a
# build dir that is not literally "build" (build-280, build-release, ...) or a
# second notebook could not use this script at all.
#   NOTEBOOK=trade_recording_perf.ipynb ./run_tutorial.sh
#   BUILD_DIR=build-280               ./run_tutorial.sh
NB="${HERE}/${NOTEBOOK:-cashflow_tutorial.ipynb}"
# SDK location, in order of preference: an explicit AADCNG_SDK; then whatever the
# existing build was configured with, so this just works after a build; then the
# sibling-checkout convention. ${ROOT}/build is spelled out because B is assigned
# below this point.
SDK="${AADCNG_SDK:-}"
if [ -z "$SDK" ] && [ -f "${ROOT}/build/CMakeCache.txt" ]; then
    SDK="$(sed -n 's|^CMAKE_PREFIX_PATH:[^=]*=\([^;]*\).*|\1|p' "${ROOT}/build/CMakeCache.txt" | head -1)"
fi
[ -n "$SDK" ] || SDK="${ROOT}/../aadc-ng-sdk"
VENV="${ROOT}/.venv-jupyter"
B="${ROOT}/${BUILD_DIR:-build}"

# Boost, same discovery order as the SDK above: explicit env, then whatever the
# build was actually configured with, then the dev-box default. It was pinned to
# /opt/boost with no override, which is a path that exists on our machines and
# on approximately no client machine -- and QuantLib needs >= 1.75, so the
# system Boost is often not a usable fallback either.
#
# BOOST_ROOT only lands in CMakeCache.txt when the configurer passed -DBOOST_ROOT.
# A client who lets CMake find Boost in config mode gets Boost_DIR and
# Boost_INCLUDE_DIR instead and no BOOST_ROOT at all, so keying on BOOST_ROOT
# alone silently falls back to the hardcoded path this is meant to remove.
# Derive from whichever of the three the cache actually has.
BOOST="${BOOST_ROOT:-}"
if [ -z "$BOOST" ] && [ -f "${B}/CMakeCache.txt" ]; then
    BOOST="$(sed -n 's|^BOOST_ROOT:[^=]*=\(.*\)|\1|p' "${B}/CMakeCache.txt" | head -1)"
    # .../include -> ...
    [ -n "$BOOST" ] || BOOST="$(sed -n 's|^Boost_INCLUDE_DIR:[^=]*=\(.*\)/include$|\1|p' \
                                  "${B}/CMakeCache.txt" | head -1)"
    # .../lib/cmake/Boost-1.82.0 -> ...
    [ -n "$BOOST" ] || BOOST="$(sed -n 's|^Boost_DIR:[^=]*=\(.*\)/lib/cmake/Boost-[^/]*$|\1|p' \
                                  "${B}/CMakeCache.txt" | head -1)"
fi
[ -n "$BOOST" ] || BOOST=/opt/boost
[ -d "$BOOST/lib" ] || {
    echo "Boost not found at ${BOOST}/lib" >&2
    echo "  set it explicitly:  BOOST_ROOT=/path/to/boost $0 $*" >&2
    echo "  QuantLib requires Boost >= 1.75." >&2
    exit 1; }

[ -d "$SDK/lib" ] || {
    echo "aadc-ng SDK not found at ${SDK:-<unset>}" >&2
    echo "" >&2
    echo "  point at an unpacked SDK:  AADCNG_SDK=/path/to/aadc-ng-sdk $0 $*" >&2
    echo "  or fetch one:              AADCNG_SDK_BASE=<url> ../aadc-valuation-worker/GET-SDK.sh 2.3.0" >&2
    echo "" >&2
    echo "aadc-ng is a separate download (https://matlogica.com) and is not" >&2
    echo "vendored in this repository." >&2
    exit 1; }
ls "${B}/python/"*.so >/dev/null 2>&1 || {
    echo "aadc_ore_pricing not built at ${B}/python" >&2
    echo "  see ${ROOT}/BUILD.md -- note BUILD_ORE_PYTHON defaults OFF" >&2
    exit 1; }

# The four ORE .so directories plus boost; the loader needs all of them.
export LD_LIBRARY_PATH="${SDK}/lib:${BOOST}/lib:${B}:${B}/3rdparty/ORE/QuantLib/ql:${B}/3rdparty/ORE/QuantExt/qle:${B}/3rdparty/ORE/OREData/ored:${B}/3rdparty/ORE/OREAnalytics/orea${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PYTHONPATH="${B}/python${PYTHONPATH:+:$PYTHONPATH}"
unset AADC_FD_CHECK || true      # arms print marks; forces the interpreter

RUNNER="${ROOT}/tools/run_notebook.py"

case "${1:---exec}" in
  --exec) exec python3 "$RUNNER" "$NB" ;;
  --save) exec python3 "$RUNNER" "$NB" --save ;;
  --setup|--lab|--serve)
    if [ ! -x "$VENV/bin/python" ]; then
      echo "creating venv: $VENV"
      # --system-site-packages: reuse numpy/pandas AND keep the same CPython the
      # abi3 extension was built against.
      python3 -m venv --system-site-packages "$VENV"
    fi
    "$VENV/bin/python" -m pip install -q --upgrade pip
    "$VENV/bin/python" -m pip install -q jupyterlab ipykernel
    [ "${1}" = "--setup" ] && { echo "venv ready: $VENV"; exit 0; }

    PORT="${2:-8701}"
    # Fail loudly on a busy port. --ServerApp.port_retries=0 (below) makes
    # Jupyter refuse rather than silently hop to the next port, but its error is
    # a traceback; this says the useful thing instead. The 88xx range is where
    # Jupyter servers cluster by default, which is why these defaults live below
    # it -- 8890/8891/8899 were all already taken on this host.
    if (command -v ss >/dev/null && ss -ltn 2>/dev/null | grep -q ":${PORT} ") ||
       (command -v nc >/dev/null && nc -z 127.0.0.1 "$PORT" 2>/dev/null); then
        echo "port ${PORT} is already in use — pass another: $0 --lab <PORT>" >&2
        exit 1
    fi
    echo
    echo "JupyterLab on 0.0.0.0:${PORT} — open $(basename "$NB")"
    for ip in $(hostname -I 2>/dev/null); do echo "    http://${ip}:${PORT}/lab"; done
    echo "    http://127.0.0.1:${PORT}/lab"
    echo
    echo "A Jupyter server executes arbitrary code as $(whoami); 0.0.0.0 exposes that"
    echo "on every network this host is on. Token auth is left ENABLED on purpose —"
    echo "use the tokenised URL printed below."
    echo
    # port_retries=0: without it Jupyter silently moves to the next free port and
    # the URLs above would be wrong. Fail loudly instead.
    exec "$VENV/bin/jupyter" lab --notebook-dir="$HERE" --no-browser \
        --ip=0.0.0.0 --port="$PORT" --ServerApp.port_retries=0 \
        --ServerApp.allow_remote_access=True ;;
  *) echo "unknown option: $1  (--exec | --save | --lab [PORT] | --setup)" >&2; exit 1 ;;
esac
