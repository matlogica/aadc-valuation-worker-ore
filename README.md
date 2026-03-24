# AADC Valuation Worker - ORE Backend

ORE/QuantLib backend for the AADC Valuation Worker.

## Setup

```bash
# 1. Clone with submodules
git clone --recursive <repo-url>
cd aadc-valuation-worker-ore

# 2. Download AADC SDK
export AADC_DOWNLOAD_URL="<your-aadc-url>"
./get_dependencies.sh

# 3. Build
mkdir build && cd build
cmake ..
make
```

## Python Usage

```python
from aadc_valuation_worker_ore import OREValuationWorker, OREConfig
from aadc_valuation_worker import CalculateOptions, TradeId, ScopeId
```

## Structure

- `3rdparty/aadc-valuation-worker/` - Core engine (submodule)
- `3rdparty/ORE/` - ORE library (submodule, aadc-compatible branch)
- `src/` - ORE backend implementation
- `python/` - Python bindings for OREValuationWorker
- `tests/` - ORE-specific tests
