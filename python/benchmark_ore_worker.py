"""
Benchmarks for AADCPricingWorker — bulk trade load, market tick simulation,
incremental add timing.

Uses the FX-only stripped ORE market in testdata/fx with randomly generated
2-leg fixed/fixed swap trades (FX-spot-like, e.g. EUR pay / USD receive).

Run:
    LD_LIBRARY_PATH=<aadc>:<boost>:build PYTHONPATH=build/python \\
        python3 -m pytest python/benchmark_ore_worker.py -v -s

Override defaults with env vars:
    BENCH_NUM_TRADES=1000000      total trades to add
    BENCH_BATCH_SIZE=50000        trades per add_trades() call
    BENCH_NUM_TICKS=20            number of market tick updates to simulate
    BENCH_INCREMENTAL_ADD=1000    trades added on top of existing portfolio
                                  to measure incremental add time
    FX_DIR=/path/to/fx            override default testdata/fx location
"""

import math
import os
import random
import sys
import time

import numpy as np
import pytest

aadc = pytest.importorskip("aadc_ore_pricing")

from aadc_ore_pricing import (
    AADCPricingWorker,
    OREConfig,
    CalculateOptions,
    TradeId,
)

# ─── Configuration ──────────────────────────────────────────────────────────

SAMPLE_INPUTS_DIR = os.environ.get(
    "FX_DIR",
    os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                 "testdata", "fx"),
)
ORE_XML_PATH = os.path.join(SAMPLE_INPUTS_DIR, "ore.xml")

NUM_TRADES = int(os.environ.get("BENCH_NUM_TRADES", "1000000"))
BATCH_SIZE = int(os.environ.get("BENCH_BATCH_SIZE", "50000"))
NUM_TICKS = int(os.environ.get("BENCH_NUM_TICKS", "20"))
INCREMENTAL_ADD = int(os.environ.get("BENCH_INCREMENTAL_ADD", "1000"))

# Currencies present in Examples/Exposure todaysmarket — limit pairs to these
# so all generated FxForwards can be priced against the configured curves.
CURRENCIES = ["EUR", "USD", "GBP", "CHF", "JPY"]

pytestmark = pytest.mark.skipif(
    not os.path.exists(ORE_XML_PATH),
    reason=f"ORE test data not found at {SAMPLE_INPUTS_DIR}",
)


# ─── XML generators ─────────────────────────────────────────────────────────

# 2-leg fixed/fixed swap encoding of an FX trade. Both legs schedule
# [2000-01-01, settlement]; with rate=1.0 the leg PV is the discounted notional,
# so the trade NPV = DF1*N1 - DF2*N2 (converted via FX rates to base ccy).
_TRADE_TPL = """<Trade id="FxSpot_{tid}_{ccy1}{ccy2}"><TradeType>Swap</TradeType>\
<Envelope><CounterParty>cp</CounterParty><NettingSetId>ns</NettingSetId>\
<AdditionalFields/></Envelope>\
<SwapData>\
<LegData><LegType>Fixed</LegType><Payer>true</Payer><Currency>{ccy1}</Currency>\
<Notionals><Notional>{not1}</Notional></Notionals>\
<DayCounter>1/1</DayCounter><PaymentConvention>MF</PaymentConvention>\
<FixedLegData><Rates><Rate>1.0</Rate></Rates></FixedLegData>\
<ScheduleData><Dates><Dates><Date>2000-01-01</Date><Date>{settle}</Date></Dates></Dates></ScheduleData>\
</LegData>\
<LegData><LegType>Fixed</LegType><Payer>false</Payer><Currency>{ccy2}</Currency>\
<Notionals><Notional>{not2}</Notional></Notionals>\
<DayCounter>1/1</DayCounter><PaymentConvention>MF</PaymentConvention>\
<FixedLegData><Rates><Rate>1.0</Rate></Rates></FixedLegData>\
<ScheduleData><Dates><Dates><Date>2000-01-01</Date><Date>{settle}</Date></Dates></Dates></ScheduleData>\
</LegData>\
</SwapData></Trade>"""

# Approximate FX rates (vs USD) — kept consistent with random_fx_portfolio.py.
_FX_RATES = {
    "EUR": 1.0848, "GBP": 1.27, "CHF": 1 / 1.1331, "JPY": 0.00673, "USD": 1.0,
}

# Settlement dates spread 1–30 days after asof 2016-02-05.
_SETTLE_DATES = ["2016-02-08", "2016-02-15", "2016-03-01", "2016-03-15",
                 "2017-02-05", "2018-02-05", "2020-02-05", "2025-02-05"]


def _make_batch_xml(start_id: int, count: int, rng: random.Random) -> str:
    """Build a Portfolio XML containing `count` random FX-spot-like trades."""
    parts = ['<?xml version="1.0"?><Portfolio>']
    for i in range(count):
        ccy1 = rng.choice(CURRENCIES)
        ccy2 = rng.choice([c for c in CURRENCIES if c != ccy1])
        not1 = round(rng.uniform(1e4, 3.5e6), 2)
        not2 = round(-not1 * _FX_RATES[ccy1] / _FX_RATES[ccy2], 2)
        parts.append(_TRADE_TPL.format(
            tid=start_id + i, ccy1=ccy1, ccy2=ccy2,
            not1=not1, not2=not2, settle=rng.choice(_SETTLE_DATES),
        ))
    parts.append("</Portfolio>")
    return "".join(parts)


# ─── Fixtures ───────────────────────────────────────────────────────────────

@pytest.fixture(scope="module")
def ore_config():
    config = OREConfig()
    config.from_ore_xml(ORE_XML_PATH)
    config.build()
    return config


# ─── Benchmarks ─────────────────────────────────────────────────────────────

class TestBenchmarkBulkAdd:

    def test_add_random_fx_trades(self, ore_config):
        """Add NUM_TRADES random FX trades in batches; report timing."""
        rng = random.Random(42)
        worker = AADCPricingWorker(ore_config)

        n_batches = (NUM_TRADES + BATCH_SIZE - 1) // BATCH_SIZE
        print(f"\n  Adding {NUM_TRADES:,} trades in {n_batches} batches of {BATCH_SIZE:,}",
              file=sys.stderr)

        total_xml_bytes = 0
        total_add_secs = 0.0
        next_id = 1

        for b in range(n_batches):
            batch_n = min(BATCH_SIZE, NUM_TRADES - b * BATCH_SIZE)

            t0 = time.perf_counter()
            xml = _make_batch_xml(next_id, batch_n, rng)
            t_gen = time.perf_counter() - t0
            total_xml_bytes += len(xml)

            t0 = time.perf_counter()
            worker.add_trades(xml)
            t_add = time.perf_counter() - t0
            total_add_secs += t_add
            next_id += batch_n

            if b == 0 or (b + 1) % max(1, n_batches // 10) == 0 or b == n_batches - 1:
                print(f"  [{b+1:3}/{n_batches}] gen={t_gen:.2f}s add={t_add:.2f}s "
                      f"({batch_n/t_add:.0f} trades/s)", file=sys.stderr)

        print(f"\n  TOTAL ADD: {NUM_TRADES:,} trades in {total_add_secs:.1f}s "
              f"({NUM_TRADES/total_add_secs:.0f} trades/s)", file=sys.stderr)
        print(f"  XML volume: {total_xml_bytes/1e9:.2f} GB", file=sys.stderr)

        # Sanity check: worker holds them all
        # (no API to count trades directly; just ensure next add still works)
        assert next_id == NUM_TRADES + 1


class TestBenchmarkMarketTicks:

    def test_market_tick_revaluation(self, ore_config):
        """Add a portfolio, then simulate NUM_TICKS market data updates with
        re-pricing on each. Reports per-tick timing."""
        rng = random.Random(42)
        worker = AADCPricingWorker(ore_config)

        # Build a moderate portfolio: 100k trades by default — enough to
        # measure pricing time, not so large that initial add dominates the bench.
        bench_size = min(100_000, NUM_TRADES)
        print(f"\n  Loading {bench_size:,} trades for tick benchmark...",
              file=sys.stderr)
        n_batches = (bench_size + BATCH_SIZE - 1) // BATCH_SIZE
        load_start = time.perf_counter()
        next_id = 1
        for b in range(n_batches):
            batch_n = min(BATCH_SIZE, bench_size - b * BATCH_SIZE)
            xml = _make_batch_xml(next_id, batch_n, rng)
            worker.add_trades(xml)
            next_id += batch_n
        print(f"  Load done in {time.perf_counter()-load_start:.1f}s",
              file=sys.stderr)

        opts = CalculateOptions()
        opts.compute_risk = False  # NPV only for tick simulation

        # Initial calculate (records the AADC tape — typically expensive)
        t0 = time.perf_counter()
        worker.calculate(opts)
        t_initial = time.perf_counter() - t0
        print(f"  Initial calculate (tape recording): {t_initial:.2f}s",
              file=sys.stderr)

        # Snapshot baseline market data
        base = worker.get_market_data().copy()
        n_inputs = len(base)
        print(f"  Market inputs: {n_inputs:,}", file=sys.stderr)

        # Simulate ticks: small random bumps to a subset of inputs
        tick_times = []
        bump_size = 1e-4  # 1bp
        for tick in range(NUM_TICKS):
            new_data = base + rng.uniform(-bump_size, bump_size) * np.random.RandomState(
                tick).standard_normal(n_inputs)
            worker.set_market_data(new_data)

            t0 = time.perf_counter()
            worker.calculate(opts)
            tick_secs = time.perf_counter() - t0
            tick_times.append(tick_secs)

        ticks = np.array(tick_times)
        print(f"\n  TICK TIMING ({NUM_TICKS} ticks, {bench_size:,} trades):", file=sys.stderr)
        print(f"    mean={ticks.mean()*1000:.1f}ms  p50={np.percentile(ticks,50)*1000:.1f}ms  "
              f"p95={np.percentile(ticks,95)*1000:.1f}ms  max={ticks.max()*1000:.1f}ms",
              file=sys.stderr)
        print(f"    throughput: {bench_size/ticks.mean():,.0f} trade-revaluations/s",
              file=sys.stderr)


class TestBenchmarkIncrementalAdd:

    def test_incremental_add_to_large_portfolio(self, ore_config):
        """After loading a large portfolio, measure the per-trade cost of
        adding INCREMENTAL_ADD additional trades one-batch-at-a-time."""
        rng = random.Random(42)
        worker = AADCPricingWorker(ore_config)

        # Pre-load
        baseline_size = min(100_000, NUM_TRADES)
        print(f"\n  Pre-loading {baseline_size:,} trades...", file=sys.stderr)
        n_batches = (baseline_size + BATCH_SIZE - 1) // BATCH_SIZE
        next_id = 1
        for b in range(n_batches):
            batch_n = min(BATCH_SIZE, baseline_size - b * BATCH_SIZE)
            worker.add_trades(_make_batch_xml(next_id, batch_n, rng))
            next_id += batch_n

        # Now measure: add INCREMENTAL_ADD trades, both as one big batch and
        # as a loop of single-trade XML calls.
        # 1) Single batch
        xml = _make_batch_xml(next_id, INCREMENTAL_ADD, rng)
        t0 = time.perf_counter()
        worker.add_trades(xml)
        t_batch = time.perf_counter() - t0
        next_id += INCREMENTAL_ADD
        print(f"\n  Add {INCREMENTAL_ADD:,} as single batch: {t_batch*1000:.1f}ms "
              f"({INCREMENTAL_ADD/t_batch:.0f} trades/s)", file=sys.stderr)

        # 2) One-by-one (only sample, otherwise this can be very slow at 1M)
        single_count = min(100, INCREMENTAL_ADD)
        single_times = []
        for i in range(single_count):
            xml = _make_batch_xml(next_id, 1, rng)
            t0 = time.perf_counter()
            worker.add_trades(xml)
            single_times.append(time.perf_counter() - t0)
            next_id += 1
        st = np.array(single_times)
        print(f"  Add 1 trade (n={single_count}): mean={st.mean()*1000:.2f}ms  "
              f"p50={np.percentile(st,50)*1000:.2f}ms  p95={np.percentile(st,95)*1000:.2f}ms",
              file=sys.stderr)
