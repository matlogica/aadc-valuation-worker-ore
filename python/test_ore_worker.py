"""
Tests for ORE AADCPricingWorker Python bindings.

Mirrors the C++ test suite in OREWorker/tests/aadcpricingworker.cpp.
Uses the FX-only stripped ORE market in testdata/fx (EUR/USD/GBP/CHF/JPY).

Run:
    LD_LIBRARY_PATH=<ore_libs>:<aadc_lib> PYTHONPATH=build python3 -m pytest python/test_ore_worker.py -v
"""

import math
import os
import numpy as np
import pytest

# ═══════════════════════════════════════════════════════════════════════════
# Module import
# ═══════════════════════════════════════════════════════════════════════════

aadc = pytest.importorskip("aadc_ore_pricing")

from aadc_ore_pricing import (
    AADCPricingWorker,
    OREConfig,
    CalculateOptions,
    TradeId,
    ScopeId,
    MarketInputId,
    SensitivityId,
    BucketId,
    TradeIdArray,
    ScopeIdArray,
    MarketInputIdArray,
    MarketInputType,
    InMemoryResultStorage,
)

# ═══════════════════════════════════════════════════════════════════════════
# Test data paths
# ═══════════════════════════════════════════════════════════════════════════

SAMPLE_INPUTS_DIR = os.environ.get(
    "FX_DIR",
    os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                 "testdata", "fx"),
)
ORE_XML_PATH = os.path.join(SAMPLE_INPUTS_DIR, "ore.xml")
PORTFOLIO_PATH = os.path.join(SAMPLE_INPUTS_DIR, "Input", "portfolio.xml")
PORTFOLIO_10K_PATH = PORTFOLIO_PATH  # same portfolio (5 trades — small)

# Skip all tests if test data not found
pytestmark = pytest.mark.skipif(
    not os.path.exists(ORE_XML_PATH),
    reason=f"ORE test data not found at {SAMPLE_INPUTS_DIR}"
)


# ═══════════════════════════════════════════════════════════════════════════
# Fixtures
# ═══════════════════════════════════════════════════════════════════════════

@pytest.fixture(scope="module")
def ore_config():
    """Build OREConfig once for all tests (expensive - builds TodaysMarket)."""
    config = OREConfig()
    config.from_ore_xml(ORE_XML_PATH)
    config.build()
    assert config.is_built()
    return config


def read_portfolio_xml(path=PORTFOLIO_PATH):
    """Read portfolio XML file as string."""
    with open(path) as f:
        return f.read()


SWAP_PORTFOLIO_XML = """<?xml version="1.0"?>
<Portfolio>
  <Trade id="Swap_5y_EUR">
    <TradeType>Swap</TradeType>
    <Envelope>
      <CounterParty>CPTY_A</CounterParty>
      <NettingSetId>CPTY_A</NettingSetId>
      <AdditionalFields/>
    </Envelope>
    <SwapData>
      <LegData>
        <LegType>Fixed</LegType>
        <Payer>false</Payer>
        <Currency>EUR</Currency>
        <Notionals><Notional>10000000</Notional></Notionals>
        <DayCounter>30/360</DayCounter>
        <PaymentConvention>F</PaymentConvention>
        <FixedLegData><Rates><Rate>0.02</Rate></Rates></FixedLegData>
        <ScheduleData><Rules>
          <StartDate>20160301</StartDate><EndDate>20210301</EndDate>
          <Tenor>1Y</Tenor><Calendar>TARGET</Calendar>
          <Convention>F</Convention><TermConvention>F</TermConvention>
          <Rule>Forward</Rule><EndOfMonth/><FirstDate/><LastDate/>
        </Rules></ScheduleData>
      </LegData>
      <LegData>
        <LegType>Floating</LegType>
        <Payer>true</Payer>
        <Currency>EUR</Currency>
        <Notionals><Notional>10000000</Notional></Notionals>
        <DayCounter>A360</DayCounter>
        <PaymentConvention>MF</PaymentConvention>
        <FloatingLegData>
          <Index>EUR-EURIBOR-6M</Index>
          <Spreads><Spread>0.0</Spread></Spreads>
          <IsInArrears>false</IsInArrears><FixingDays>2</FixingDays>
        </FloatingLegData>
        <ScheduleData><Rules>
          <StartDate>20160301</StartDate><EndDate>20210301</EndDate>
          <Tenor>6M</Tenor><Calendar>TARGET</Calendar>
          <Convention>MF</Convention><TermConvention>MF</TermConvention>
          <Rule>Forward</Rule><EndOfMonth/><FirstDate/><LastDate/>
        </Rules></ScheduleData>
      </LegData>
    </SwapData>
  </Trade>
</Portfolio>"""


# Inline FxForward EUR/USD (matches Examples/Exposure portfolio_fx.xml shape).
FX_PORTFOLIO_XML = """<?xml version="1.0"?>
<Portfolio>
  <Trade id="FxSpot_INLINE">
    <TradeType>FxForward</TradeType>
    <Envelope>
      <CounterParty>CPTY_A</CounterParty>
      <NettingSetId>CPTY_A</NettingSetId>
      <AdditionalFields/>
    </Envelope>
    <FxForwardData>
      <ValueDate>2026-03-01</ValueDate>
      <BoughtCurrency>EUR</BoughtCurrency>
      <BoughtAmount>1000000</BoughtAmount>
      <SoldCurrency>USD</SoldCurrency>
      <SoldAmount>1100000</SoldAmount>
    </FxForwardData>
  </Trade>
</Portfolio>"""


# ═══════════════════════════════════════════════════════════════════════════
# OREConfig tests
# ═══════════════════════════════════════════════════════════════════════════

class TestOREConfig:
    def test_config_properties(self, ore_config):
        """Test OREConfig properties after build."""
        assert ore_config.is_built()
        assert ore_config.asof_date != ""
        assert ore_config.base_currency != ""

    def test_config_not_built(self):
        """Test OREConfig before build."""
        config = OREConfig()
        assert not config.is_built()
        assert config.asof_date == ""
        assert config.base_currency == "USD"


# ═══════════════════════════════════════════════════════════════════════════
# Scope management tests
# ═══════════════════════════════════════════════════════════════════════════

class TestScopeManagement:
    def test_register_scopes(self, ore_config):
        """Test scope registration and lookup."""
        worker = AADCPricingWorker(ore_config)

        scope1 = worker.register_aggregation_scope("DESK_A")
        scope2 = worker.register_aggregation_scope("DESK_B")

        assert scope1.value > 0
        assert scope2.value > 0
        assert scope1 != scope2

    def test_scope_idempotency(self, ore_config):
        """Registering same scope name returns same ID."""
        worker = AADCPricingWorker(ore_config)

        scope1 = worker.register_aggregation_scope("DESK_A")
        scope1_again = worker.register_aggregation_scope("DESK_A")
        assert scope1 == scope1_again

    def test_scope_lookups(self, ore_config):
        """Test scope name/ID lookups."""
        worker = AADCPricingWorker(ore_config)

        scope1 = worker.register_aggregation_scope("DESK_A")
        scope2 = worker.register_aggregation_scope("DESK_B")

        assert worker.get_scope_id("DESK_A") == scope1
        assert worker.get_scope_id("DESK_B") == scope2
        assert worker.get_scope_id("UNKNOWN").value == -1

        assert worker.get_scope_string_id(scope1) == "DESK_A"
        assert worker.get_scope_string_id(scope2) == "DESK_B"

    def test_default_scope(self, ore_config):
        """DEFAULT scope is always available."""
        worker = AADCPricingWorker(ore_config)

        default_id = worker.get_default_scope_id()
        assert default_id.value == 0
        assert worker.get_scope_id("DEFAULT") == default_id

    def test_scope_count(self, ore_config):
        """Scope count includes DEFAULT scope."""
        worker = AADCPricingWorker(ore_config)

        assert worker.scope_count() == 1  # DEFAULT only

        worker.register_aggregation_scope("DESK_A")
        worker.register_aggregation_scope("DESK_B")
        assert worker.scope_count() == 3  # DEFAULT + 2

    def test_get_all_scope_ids(self, ore_config):
        """get_all_scope_ids returns all registered scopes."""
        worker = AADCPricingWorker(ore_config)
        worker.register_aggregation_scope("DESK_A")
        worker.register_aggregation_scope("DESK_B")

        scope_ids = worker.get_all_scope_ids()
        assert isinstance(scope_ids, ScopeIdArray)
        assert len(scope_ids) == 3  # DEFAULT + 2


# ═══════════════════════════════════════════════════════════════════════════
# Trade management tests
# ═══════════════════════════════════════════════════════════════════════════

class TestTradeManagement:
    def test_add_trades(self, ore_config):
        """Test adding trades from XML string."""
        worker = AADCPricingWorker(ore_config)
        scope = worker.register_aggregation_scope("ALL")

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml, scope_ids=np.array([scope.value], dtype=np.int64))

        assert len(trade_ids) > 0
        assert isinstance(trade_ids, TradeIdArray)
        assert worker.total_trade_count() == len(trade_ids)
        assert worker.active_trade_count() == len(trade_ids)
        assert worker.num_kernels() == 1

    def test_trade_lookups(self, ore_config):
        """Test trade string ID lookups."""
        worker = AADCPricingWorker(ore_config)

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)

        for tid_val in trade_ids:
            tid = TradeId(int(tid_val))
            name = worker.get_trade_string_id(tid)
            assert name != ""
            assert worker.get_trade_id(name) == tid
            assert not worker.is_trade_cancelled(tid)

    def test_add_trades_default_scope(self, ore_config):
        """Trades go to DEFAULT scope when no scope specified."""
        worker = AADCPricingWorker(ore_config)

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)

        default_id = worker.get_default_scope_id()
        trades_in_default = worker.get_trades_in_scope(default_id)
        assert len(trades_in_default) == len(trade_ids)

    def test_trade_scope_assignment(self, ore_config):
        """Trades are frozen to scopes at add time."""
        worker = AADCPricingWorker(ore_config)
        scope_a = worker.register_aggregation_scope("DESK_A")
        scope_b = worker.register_aggregation_scope("DESK_B")

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(
            xml, scope_ids=np.array([scope_a.value, scope_b.value], dtype=np.int64)
        )

        # Trades should be in both scopes
        assert len(worker.get_trades_in_scope(scope_a)) == len(trade_ids)
        assert len(worker.get_trades_in_scope(scope_b)) == len(trade_ids)

        # Each trade should report both scopes
        for tid_val in trade_ids:
            tid = TradeId(int(tid_val))
            scopes = worker.get_scopes_for_trade(tid)
            assert len(scopes) == 2

    def test_add_trades_with_ids(self, ore_config):
        """Test adding trades with user-provided IDs."""
        worker = AADCPricingWorker(ore_config)

        xml = read_portfolio_xml()
        # Portfolio has 5 trades; generate matching user IDs
        n_trades = xml.count("<Trade id=")
        user_ids = np.array([5000 + i for i in range(n_trades)], dtype=np.int64)

        result_ids = worker.add_trades_with_ids(xml, user_ids)
        assert len(result_ids) == n_trades
        assert int(result_ids[0]) == 5000

        # Verify lookup
        first_name = worker.get_trade_string_id(TradeId(5000))
        assert first_name != ""
        assert worker.get_trade_id(first_name) == TradeId(5000)


# ═══════════════════════════════════════════════════════════════════════════
# Cancel / restore tests
# ═══════════════════════════════════════════════════════════════════════════

class TestCancelRestore:
    def test_cancel_trade(self, ore_config):
        """Test cancelling a trade."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)
        initial_active = worker.active_trade_count()

        first_tid = TradeId(int(trade_ids[0]))
        worker.cancel_trades(np.array([first_tid.value], dtype=np.int64))

        assert worker.is_trade_cancelled(first_tid)
        assert worker.active_trade_count() == initial_active - 1
        assert worker.total_trade_count() == initial_active  # Total unchanged

    def test_restore_trade(self, ore_config):
        """Test restoring a cancelled trade."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)
        initial_active = worker.active_trade_count()

        first_tid = TradeId(int(trade_ids[0]))
        worker.cancel_trades(np.array([first_tid.value], dtype=np.int64))
        assert worker.is_trade_cancelled(first_tid)

        worker.restore_trades(np.array([first_tid.value], dtype=np.int64))
        assert not worker.is_trade_cancelled(first_tid)
        assert worker.active_trade_count() == initial_active

    def test_active_trade_ids_excludes_cancelled(self, ore_config):
        """get_active_trade_ids excludes cancelled; get_all_trade_ids includes them."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)
        n = len(trade_ids)

        first_tid = TradeId(int(trade_ids[0]))
        worker.cancel_trades(np.array([first_tid.value], dtype=np.int64))

        active_ids = worker.get_active_trade_ids()
        all_ids = worker.get_all_trade_ids()

        assert len(active_ids) == n - 1
        assert len(all_ids) == n
        assert first_tid.value not in [int(x) for x in active_ids]
        assert first_tid.value in [int(x) for x in all_ids]


# ═══════════════════════════════════════════════════════════════════════════
# Market data tests
# ═══════════════════════════════════════════════════════════════════════════

class TestMarketData:
    def test_market_input_consolidation(self, ore_config):
        """After addTrades, market inputs are consolidated from kernel."""
        worker = AADCPricingWorker(ore_config)
        assert worker.get_market_input_count() == 0

        xml = read_portfolio_xml()
        worker.add_trades(xml)

        count = worker.get_market_input_count()
        assert count > 0

        input_ids = worker.get_market_input_ids()
        assert isinstance(input_ids, MarketInputIdArray)
        assert len(input_ids) == count

    def test_market_input_names(self, ore_config):
        """Each market input has a name, and reverse lookup works."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        input_ids = worker.get_market_input_ids()
        for iid_val in input_ids:
            iid = MarketInputId(int(iid_val))
            name = worker.get_market_input_name(iid)
            assert name != ""
            assert worker.get_market_input_id(name) == iid

    def test_market_input_unknown(self, ore_config):
        """Unknown market input name returns MarketInputId(-1)."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        assert worker.get_market_input_id("UNKNOWN_INPUT").value == -1

    def test_market_input_types(self, ore_config):
        """Market input types are valid and mostly DiscountFactor for swaps."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        types = worker.get_market_input_types()
        assert len(types) == worker.get_market_input_count()

        df_count = sum(1 for t in types if t == MarketInputType.DiscountFactor)
        assert df_count > 0

    def test_get_set_market_data(self, ore_config):
        """Test get/set market data round-trip."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        count = worker.get_market_input_count()
        initial_data = worker.get_market_data()
        assert len(initial_data) == count

        # Set new data
        new_data = np.full(count, 0.03)
        worker.set_market_data(new_data)

        retrieved = worker.get_market_data()
        np.testing.assert_allclose(retrieved, new_data)
        assert worker.is_market_data_dirty()

    def test_set_market_data_wrong_size(self, ore_config):
        """Setting market data with wrong size raises."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        count = worker.get_market_input_count()
        with pytest.raises(RuntimeError):
            worker.set_market_data(np.zeros(count + 1))

    def test_update_market_data(self, ore_config):
        """Test partial market data update."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        input_ids = worker.get_market_input_ids()
        assert len(input_ids) >= 2

        # Update first two inputs
        update_ids = np.array([int(input_ids[0]), int(input_ids[1])], dtype=np.int64)
        update_vals = np.array([0.05, 0.06])
        worker.update_market_data(update_ids, update_vals)

        assert worker.is_market_data_dirty()

    def test_market_input_registration(self, ore_config):
        """Test pre-registering market inputs with user IDs."""
        # First discover inputs
        discovery_worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        discovery_worker.add_trades(xml)

        discovered_ids = discovery_worker.get_market_input_ids()
        names = [
            discovery_worker.get_market_input_name(MarketInputId(int(iid)))
            for iid in discovered_ids
        ]

        # Now create worker with pre-registered inputs
        worker = AADCPricingWorker(ore_config)
        assert worker.get_allow_unregistered_market_inputs()

        user_ids = np.array([1000 + i for i in range(len(names))], dtype=np.int64)
        worker.register_market_inputs_with_ids(names, user_ids)

        # Should have enabled strict mode
        assert not worker.get_allow_unregistered_market_inputs()
        assert worker.get_market_input_count() == len(names)

        # Verify IDs
        for i, name in enumerate(names):
            assert worker.get_market_input_id(name) == MarketInputId(1000 + i)

        # Add trades - should use pre-registered inputs
        worker.add_trades(xml)

        final_ids = worker.get_market_input_ids()
        assert len(final_ids) == len(user_ids)

    def test_strict_mode_rejects_unregistered(self, ore_config):
        """Strict mode throws when kernel discovers unregistered inputs."""
        worker = AADCPricingWorker(ore_config)

        # Register only a fake input
        worker.register_market_input_with_id("FAKE_INPUT", 9999)
        assert not worker.get_allow_unregistered_market_inputs()

        xml = read_portfolio_xml()
        with pytest.raises(RuntimeError):
            worker.add_trades(xml)

    def test_strict_mode_reenable(self, ore_config):
        """Can re-enable auto-allocation after strict mode."""
        worker = AADCPricingWorker(ore_config)
        worker.register_market_input_with_id("FAKE_INPUT", 8888)
        assert not worker.get_allow_unregistered_market_inputs()

        worker.set_allow_unregistered_market_inputs(True)
        assert worker.get_allow_unregistered_market_inputs()

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)
        assert len(trade_ids) > 0


# ═══════════════════════════════════════════════════════════════════════════
# Pricing tests
# ═══════════════════════════════════════════════════════════════════════════

class TestPricing:
    def test_calculate_basic(self, ore_config):
        """Basic calculate and get_prices."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)
        assert len(trade_ids) > 0

        worker.calculate()
        assert not worker.is_market_data_dirty()

        prices = worker.get_prices()
        assert len(prices) == len(trade_ids)

        # Prices should be finite numbers
        for p in prices:
            assert math.isfinite(p)

    def test_get_price_before_calculate_raises(self, ore_config):
        """Getting prices before calculate raises."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)

        with pytest.raises(RuntimeError):
            worker.get_prices()
        with pytest.raises(RuntimeError):
            worker.get_price(TradeId(int(trade_ids[0])))

    def test_get_price_single(self, ore_config):
        """get_price returns same value as get_prices for same trade."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)

        worker.calculate()

        all_trade_ids = worker.get_all_trade_ids()
        prices = worker.get_prices()

        for i, tid_val in enumerate(all_trade_ids):
            tid = TradeId(int(tid_val))
            single_price = worker.get_price(tid)
            assert abs(single_price - prices[i]) < 1e-10

    def test_price_changes_with_market_data(self, ore_config):
        """NPV changes when market data is bumped."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)

        # Initial calculation
        worker.calculate()
        prices_before = worker.get_prices().copy()

        # Bump market data +10bp
        market_data = worker.get_market_data()
        worker.set_market_data(market_data + 0.001)
        assert worker.is_market_data_dirty()

        # Recalculate
        worker.calculate()
        prices_after = worker.get_prices()

        # At least one price should have changed
        assert not np.allclose(prices_before, prices_after, atol=1e-6)

    def test_price_by_scope(self, ore_config):
        """Scope price equals sum of its trade prices."""
        worker = AADCPricingWorker(ore_config)
        scope_a = worker.register_aggregation_scope("DESK_A")
        scope_b = worker.register_aggregation_scope("DESK_B")

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(
            xml, scope_ids=np.array([scope_a.value], dtype=np.int64)
        )

        worker.calculate()

        scope_a_price = worker.get_price_by_scope(scope_a)
        scope_b_price = worker.get_price_by_scope(scope_b)

        # Scope A has the trade(s)
        trade_price = sum(worker.get_price(TradeId(int(t))) for t in trade_ids)
        assert abs(scope_a_price - trade_price) < 1e-10

        # Scope B has no trades
        assert abs(scope_b_price) < 1e-10

    def test_prices_by_scope(self, ore_config):
        """get_prices_by_scope returns array parallel to get_all_scope_ids."""
        worker = AADCPricingWorker(ore_config)
        worker.register_aggregation_scope("DESK_A")
        worker.register_aggregation_scope("DESK_B")

        xml = read_portfolio_xml()
        worker.add_trades(xml)
        worker.calculate()

        scope_ids = worker.get_all_scope_ids()
        scope_prices = worker.get_prices_by_scope()
        assert len(scope_prices) == len(scope_ids)

    def test_cancelled_trade_pricing(self, ore_config):
        """Cancelled trade has 0 NPV; restored trade has original NPV."""
        worker = AADCPricingWorker(ore_config)
        scope = worker.register_aggregation_scope("ALL")

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(
            xml, scope_ids=np.array([scope.value], dtype=np.int64)
        )

        # Calculate with active trade
        worker.calculate()
        active_price = worker.get_price(TradeId(int(trade_ids[0])))
        active_scope_price = worker.get_price_by_scope(scope)

        # Cancel ALL trades — scope NPV must then be zero
        all_ids = np.array([int(t) for t in trade_ids], dtype=np.int64)
        worker.cancel_trades(all_ids)
        worker.calculate()

        for t in trade_ids:
            assert abs(worker.get_price(TradeId(int(t)))) < 1e-10
        assert abs(worker.get_price_by_scope(scope)) < 1e-10

        # Restore and verify first trade matches its original price
        worker.restore_trades(all_ids)
        worker.calculate()

        restored_price = worker.get_price(TradeId(int(trade_ids[0])))
        assert abs(restored_price - active_price) < 1e-10

    def test_multiple_recalculations(self, ore_config):
        """Multiple rapid recalculations with random bumps."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)

        base_data = worker.get_market_data().copy()
        n_calcs = 10

        for _ in range(n_calcs):
            bump = (np.random.random(len(base_data)) - 0.5) * 0.0001
            worker.set_market_data(base_data + bump)
            worker.calculate()

            prices = worker.get_prices()
            for p in prices:
                assert math.isfinite(p)


# ═══════════════════════════════════════════════════════════════════════════
# Sensitivity / risk tests
# ═══════════════════════════════════════════════════════════════════════════

class TestSensitivities:
    def test_sensitivity_auto_registration(self, ore_config):
        """Sensitivities are auto-registered from kernel market inputs."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        assert worker.sensitivity_count() > 0

        sensi_ids = worker.get_all_sensitivity_ids()
        assert len(sensi_ids) == worker.sensitivity_count()

        for sid_val in sensi_ids:
            sid = SensitivityId(int(sid_val))
            name = worker.get_sensitivity_name(sid)
            assert name != ""

    def test_scope_level_risk(self, ore_config):
        """Calculate with computeRisk=True produces scope sensitivities."""
        worker = AADCPricingWorker(ore_config)
        scope = worker.register_aggregation_scope("ALL")

        xml = read_portfolio_xml()
        worker.add_trades(xml, scope_ids=np.array([scope.value], dtype=np.int64))

        opts = CalculateOptions()
        opts.compute_risk = True
        worker.calculate(opts)

        sensi_ids = worker.get_sensitivity_ids_for_scope(scope)
        assert len(sensi_ids) > 0

        sensi_values = worker.get_scope_sensitivity_values(scope)
        assert len(sensi_values) == len(sensi_ids)

        # At least some sensitivities should be non-zero
        assert any(abs(v) > 1e-12 for v in sensi_values)

    def test_trade_level_risk(self, ore_config):
        """Calculate with tradeLevelRisk=True produces trade sensitivities."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(xml)

        opts = CalculateOptions()
        opts.compute_risk = True
        opts.trade_level_risk = True
        worker.calculate(opts)

        tid = TradeId(int(trade_ids[0]))
        sensi_ids = worker.get_sensitivity_ids_for_trade(tid)
        assert len(sensi_ids) > 0

        sensi_values = worker.get_trade_sensitivity_values(tid)
        assert len(sensi_values) == len(sensi_ids)
        assert any(abs(v) > 1e-12 for v in sensi_values)

    def test_bucket_registration(self, ore_config):
        """Test bucket registration and sensitivity-to-bucket mapping."""
        worker = AADCPricingWorker(ore_config)
        xml = read_portfolio_xml()
        worker.add_trades(xml)

        # Register buckets
        bucket_ir = worker.register_bucket("IR")
        bucket_fx = worker.register_bucket("FX")
        assert worker.bucket_count() == 2

        assert worker.get_bucket_name(bucket_ir) == "IR"
        assert worker.get_bucket_name(bucket_fx) == "FX"

    def test_scope_bucket_values(self, ore_config):
        """Scope bucket values aggregate sensitivities correctly."""
        worker = AADCPricingWorker(ore_config)
        scope = worker.register_aggregation_scope("ALL")

        xml = read_portfolio_xml()
        worker.add_trades(xml, scope_ids=np.array([scope.value], dtype=np.int64))

        # Register a bucket and map all sensitivities to it
        bucket = worker.register_bucket("ALL_RISK")
        sensi_ids = worker.get_all_sensitivity_ids()
        for sid_val in sensi_ids:
            sid = SensitivityId(int(sid_val))
            worker.map_sensitivity_to_bucket(sid, bucket)

        opts = CalculateOptions()
        opts.compute_risk = True
        worker.calculate(opts)

        bucket_ids = worker.get_scope_bucket_ids(scope)
        bucket_values = worker.get_scope_bucket_values(scope)

        assert len(bucket_ids) > 0
        assert len(bucket_values) == len(bucket_ids)


# ═══════════════════════════════════════════════════════════════════════════
# Result storage tests
# ═══════════════════════════════════════════════════════════════════════════

class TestResultStorage:
    def test_in_memory_storage(self, ore_config):
        """Test InMemoryResultStorage integration."""
        worker = AADCPricingWorker(ore_config)
        scope = worker.register_aggregation_scope("ALL")

        xml = read_portfolio_xml()
        trade_ids = worker.add_trades(
            xml, scope_ids=np.array([scope.value], dtype=np.int64)
        )

        storage = InMemoryResultStorage()
        worker.set_result_storage(storage)
        assert worker.get_result_storage() is not None

        opts = CalculateOptions()
        opts.compute_risk = True
        opts.trade_level = True
        opts.calculation_id = 42
        worker.calculate(opts)

        # Verify storage received results
        assert storage.get_calculation_id() == 42

        scope_npv = storage.get_scope_npv(scope)
        assert math.isfinite(scope_npv)
        assert abs(scope_npv - worker.get_price_by_scope(scope)) < 1e-10


# ═══════════════════════════════════════════════════════════════════════════
# Kernel access tests
# ═══════════════════════════════════════════════════════════════════════════

class TestKernelAccess:
    def test_kernel_count(self, ore_config):
        """Kernel count increments with addTrades calls."""
        worker = AADCPricingWorker(ore_config)
        assert worker.num_kernels() == 0

        xml = read_portfolio_xml()
        worker.add_trades(xml)
        assert worker.num_kernels() == 1

    def test_initial_state(self, ore_config):
        """Worker starts with 0 trades and 0 kernels."""
        worker = AADCPricingWorker(ore_config)

        assert worker.total_trade_count() == 0
        assert worker.active_trade_count() == 0
        assert worker.num_kernels() == 0
        assert worker.get_market_input_count() == 0

    def test_worker_requires_built_config(self):
        """Worker throws if config is not built."""
        config = OREConfig()
        assert not config.is_built()

        with pytest.raises(RuntimeError):
            AADCPricingWorker(config)


# ═══════════════════════════════════════════════════════════════════════════
# Inline portfolio tests (no file dependency for portfolio XML)
# ═══════════════════════════════════════════════════════════════════════════

class TestInlinePortfolio:
    def test_swap_from_inline_xml(self, ore_config):
        """Test adding a swap defined inline (no portfolio file)."""
        worker = AADCPricingWorker(ore_config)

        trade_ids = worker.add_trades(SWAP_PORTFOLIO_XML)
        assert len(trade_ids) == 1
        assert worker.get_trade_string_id(TradeId(int(trade_ids[0]))) == "Swap_5y_EUR"

        worker.calculate()
        npv = worker.get_price(TradeId(int(trade_ids[0])))
        assert math.isfinite(npv)

    def test_inline_swap_sensitivity(self, ore_config):
        """FX spot trade from file should have non-zero rate sensitivities."""
        worker = AADCPricingWorker(ore_config)
        portfolio_xml = open(PORTFOLIO_PATH).read()
        trade_ids = worker.add_trades(portfolio_xml)

        opts = CalculateOptions()
        opts.compute_risk = True
        opts.trade_level_risk = True
        worker.calculate(opts)

        tid = TradeId(int(trade_ids[0]))
        sensi_ids = worker.get_sensitivity_ids_for_trade(tid)
        sensi_values = worker.get_trade_sensitivity_values(tid)

        assert len(sensi_ids) > 0
        assert any(abs(v) > 1e-6 for v in sensi_values)

    def test_inline_fx_trade_add_price_risk(self, ore_config):
        """End-to-end: add FX trade from inline XML, price it, compute risk."""
        worker = AADCPricingWorker(ore_config)

        trade_ids = worker.add_trades(FX_PORTFOLIO_XML)
        assert len(trade_ids) == 1
        tid = TradeId(int(trade_ids[0]))
        assert worker.get_trade_string_id(tid) == "FxSpot_INLINE"

        opts = CalculateOptions()
        opts.compute_risk = True
        opts.trade_level_risk = True
        worker.calculate(opts)

        npv = worker.get_price(tid)
        assert math.isfinite(npv)
        assert abs(npv) > 1e-6, "FX trade NPV should be non-zero"

        sensi_ids = worker.get_sensitivity_ids_for_trade(tid)
        sensi_values = worker.get_trade_sensitivity_values(tid)
        assert len(sensi_ids) > 0
        assert any(abs(v) > 1e-6 for v in sensi_values), \
            "FX trade should have non-zero rate or FX sensitivities"
