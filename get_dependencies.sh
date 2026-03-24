#!/bin/bash
# Download dependencies for aadc-valuation-worker-ore
set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Core dependencies (AADC SDK)
"${SCRIPT_DIR}/3rdparty/aadc-valuation-worker/get_dependencies.sh"

echo ""
echo "ORE dependencies: ensure 3rdparty/ORE submodule is initialized:"
echo "  git submodule update --init --recursive"
