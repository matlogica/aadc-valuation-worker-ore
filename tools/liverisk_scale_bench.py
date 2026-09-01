"""Live-risk scale benchmark: load N trades, then price and risk them.

Drives the REAL worker API (add_trades / calculate), not just the recorder, so
it also exercises the per-add bookkeeping -- trade registry, the kernel's
inputs mapped onto the worker's consolidated market-input space, sensitivity
registry -- which is where non-linear behaviour hides. The recorder-only
benchmark (tools/liverisk_recording_bench.cpp) cannot see any of it.

    python3 tools/liverisk_scale_bench.py [DATADIR] [N] [TRADES_PER_KERNEL]
                                          [nothin] [notrade]

    DATADIR             default testdata/fxzero
    N                   trades to load, default 50000
    TRADES_PER_KERNEL   1 = one kernel per trade; 10/100 = batched
    nothin              use the DF-hook marking path instead of ThinRecordingMarket
    notrade             skip per-trade risk (the slow one on fat kernels)

Per-add latency is reported in BUCKETS rather than averaged, because it
degrades as the working set grows -- at 1M trades the last bucket ran ~1.8x
the first, so a single mean understates a large load.

WHAT IT MEASURED (1M FX forwards, aadc-ng 2.5.3, thin market):

    trades/kernel |  add(s) |  RSS(GB) | scope risk | per-trade risk
    --------------+---------+----------+------------+---------------
               10 |   189.5 |      5.2 |     2.10 s |         7.28 s
              100 |   179.3 |     11.9 |     1.12 s |        31.98 s

Per-trade risk runs one reverse PER TRADE, and on a batched kernel each of
those walks the whole tape -- so its cost grows with batch size (6.9 -> 33.2
-> 307.8 us/trade at 10/100/1000) while scope risk, one reverse per KERNEL,
gets cheaper. 10 is the better joint operating point: less memory AND 4.4x
faster per-trade risk, for ~6% slower loading.

Caveat: fxzero is 4 currency pairs of FX forwards, so tapes are small and
uniform. A book with swaps or Bermudans has larger, more varied per-trade
tapes and will move the optimum -- re-run against a representative book
before fixing the constant.
"""
import os, sys, time
import numpy as np
from aadc_ore_pricing import AADCPricingWorker, OREConfig, CalculateOptions

DATA = sys.argv[1] if len(sys.argv) > 1 else "testdata/fxzero"
N = int(sys.argv[2]) if len(sys.argv) > 2 else 50000
THIN = "nothin" not in sys.argv
CHUNK = int(sys.argv[3]) if len(sys.argv) > 3 else 1


def rss_mb():
    with open("/proc/self/statm") as f:
        return int(f.read().split()[1]) * 4096 / 1024 / 1024


PAIRS = [("EUR", "USD"), ("EUR", "GBP"), ("EUR", "CHF"), ("EUR", "JPY")]


def trade_xml(i):
    b, s = PAIRS[i % 4]
    y = 2017 + (i // 40) % 10
    m = 1 + i % 12
    d = 1 + i % 28
    return (
        '<?xml version="1.0"?>\n<Portfolio>\n'
        f'<Trade id="FXFWD_{i:06d}_{b}{s}">\n'
        "  <TradeType>FxForward</TradeType>\n"
        "  <Envelope><CounterParty>CP</CounterParty>"
        "<NettingSetId>NS</NettingSetId><AdditionalFields/></Envelope>\n"
        "  <FxForwardData>\n"
        f"    <ValueDate>{y:04d}-{m:02d}-{d:02d}</ValueDate>\n"
        f"    <BoughtCurrency>{b}</BoughtCurrency>"
        f"<BoughtAmount>{1000000 + i % 9000000}</BoughtAmount>\n"
        f"    <SoldCurrency>{s}</SoldCurrency>"
        f"<SoldAmount>{1100000 + i % 9000000}</SoldAmount>\n"
        "  </FxForwardData>\n</Trade>\n</Portfolio>\n"
    )


cfg = OREConfig()
cfg.from_ore_xml(os.path.join(DATA, "ore.xml"))
cfg.build()

w = AADCPricingWorker(cfg)
w.set_recorder_verbose(False)
if THIN:
    w.set_use_thin_market(True)

print(f"\n=== add_trades in chunks of {CHUNK} — {N} trades — "
      f"{'THIN market' if THIN else 'DF hook'} ===")
print(f"  {'bucket':>14} | {'ms/add':>8} | {'cum s':>8} | {'RSS MB':>8} | {'inputs':>7}")
print("  ---------------+----------+----------+----------+--------")

rss0 = rss_mb()
t_start = time.perf_counter()
bucket = max(N // 10, 1)
t_bucket = t_start

def chunk_xml(first, count):
    body = ""
    for j in range(first, min(first + count, N)):
        one = trade_xml(j)
        body += one[one.index("<Trade "):one.index("</Trade>") + 8] + "\n"
    return '<?xml version="1.0"?>\n<Portfolio>\n' + body + "</Portfolio>\n"


for i in range(0, N, CHUNK):
    w.add_trades(chunk_xml(i, CHUNK))
    if (i + CHUNK) % bucket < CHUNK:
        now = time.perf_counter()
        print(f"  {i + CHUNK - bucket:6d}-{i + CHUNK:6d} | "
              f"{1000 * (now - t_bucket) / bucket:8.3f} | "
              f"{now - t_start:8.1f} | {rss_mb() - rss0:8.1f} | "
              f"{w.get_market_input_count():7d}", flush=True)
        t_bucket = now

total = time.perf_counter() - t_start
print(f"\n  TOTAL add: {total:.1f}s   {1000 * total / N:.3f} ms/trade   "
      f"RSS +{rss_mb() - rss0:.1f} MB")
print(f"  kernels={(N + CHUNK - 1) // CHUNK}  trades={N}  "
      f"consolidated market inputs={w.get_market_input_count()}")

nk = (N + CHUNK - 1) // CHUNK

# price only
o = CalculateOptions()
t0 = time.perf_counter()
w.calculate(o)
print(f"\n  calculate(price only)        : {time.perf_counter() - t0:7.2f}s"
      f"   RSS +{rss_mb() - rss0:.1f} MB")

# portfolio (scope) risk: ONE reverse per kernel
o = CalculateOptions()
o.compute_risk = True
t0 = time.perf_counter()
w.calculate(o)
t_scope = time.perf_counter() - t0
print(f"  calculate(scope risk)        : {t_scope:7.2f}s"
      f"   ({1e6 * t_scope / nk:.1f} us/kernel)   RSS +{rss_mb() - rss0:.1f} MB")

# per-trade risk: ONE reverse per TRADE. With B trades on a tape each of
# those reverses walks the WHOLE tape, so this is where batching should hurt.
if "notrade" not in sys.argv:
    o = CalculateOptions()
    o.compute_risk = True
    o.trade_level_risk = True
    t0 = time.perf_counter()
    w.calculate(o)
    t_trade = time.perf_counter() - t0
    print(f"  calculate(per-trade risk)    : {t_trade:7.2f}s"
          f"   ({1e6 * t_trade / N:.1f} us/trade)   RSS +{rss_mb() - rss0:.1f} MB")
    print(f"  per-trade / scope ratio      : {t_trade / max(t_scope, 1e-9):7.1f}x")
