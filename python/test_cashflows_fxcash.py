"""Cash-settled FX forwards: the amounts must NOT be frozen at record time.

WHAT THIS GUARDS
----------------
DiscountingFxForwardEngine has two branches. The physically-settled one sets

    cf.amount = +/- tmpNominal          # the contractual notional -- a constant

and the cash-settled (NDF) one sets

    cf.amount = +/- tmpNominal / fx     # fx from fxfwd or an FX index fixing

where

    fxfwd = disc1near/disc1far * disc2far/disc2near * spotFX->value()

is a live function of both discount curves and FX spot. Both assignments used to
be wrapped in AAD_PASSIVE. On the physically-settled branch that was merely
redundant. On the cash-settled branch it froze a genuinely live value, and the
consequence was not cosmetic:

    with AAD_PASSIVE      amounts moved 0/6   report reconciles after tick: NO
    without               amounts moved 3/6   report reconciles after tick: YES

NPV was identical either way -- pricing never read cf.amount. So the defect was
invisible to any NPV or sensitivity check and only showed up as a cashflow
report that silently stopped adding up to the price after the first market move.
That is exactly the failure mode a reconciliation assertion at t0 cannot catch,
which is why the assertions below tick the market first.

Every CashFlowResults field is a QuantLib::Real (= idouble under AADC_QL), so
the wrapper was never required to compile.

WHY A SEPARATE FIXTURE
----------------------
fxzero/fx/fxbig have no <Settlement> element, and FxForward::fromXML defaults
settlement_ to "Physical". They therefore exercise only the branch whose amounts
are constants anyway, and cannot detect this bug at all.
"""
import os

import numpy as np
import pytest

from aadc_ore_pricing import (
    AADCPricingWorker, CalculateOptions, CashflowDetail, FlowAmountField,
    MarketInputId, OREConfig,
)

FIXTURE = os.path.join(os.path.dirname(__file__), "..", "testdata", "fxcash")


def make_worker():
    cwd = os.getcwd()
    os.chdir(FIXTURE)
    try:
        cfg = OREConfig(); cfg.from_ore_xml("ore.xml"); cfg.build()
        w = AADCPricingWorker(cfg)
        w.set_use_sim_market(True)
        w.set_continue_on_error(True)
        w.set_recorder_verbose(False)
        w.set_record_cashflows(True)
        scope = w.register_aggregation_scope("DESK")
        w.add_trades(open("Input/portfolio.xml").read(),
                     np.array([scope.value], dtype=np.int64))
        opts = CalculateOptions()
        opts.cashflow_detail = CashflowDetail.PER_FLOW
        w.calculate(opts)
        return w, scope, opts
    finally:
        os.chdir(cwd)


def _bump_fx(w, opts, factor):
    """Scale every FX spot risk factor. These are plain spot quotes, not the
    spreaded discount factors the irswap fixture uses, so scaling is correct."""
    names = [w.get_market_input_name(MarketInputId(int(m)))
             for m in w.get_market_input_ids()]
    fx = [i for i, n in enumerate(names) if n.startswith("FXSpot")]
    assert fx, "fixture registered no FX spot inputs"
    md = np.array(w.get_market_data()).copy()
    md[fx] = md[fx] * factor
    w.set_market_data(md)
    w.calculate(opts)


def _legs(w):
    sch = w.get_cashflow_schema()
    return np.array(sch["LegOrdinal"]), np.array(sch["Currency"])


def test_fixture_is_actually_cash_settled():
    """Guards the fixture. If <Settlement>Cash</Settlement> were dropped, every
    assertion below would still pass for the wrong reason -- the physical branch
    produces constant amounts legitimately."""
    w, _, _ = make_worker()
    leg, ccy = _legs(w)
    assert w.cashflow_count() == 6
    # Cash settlement pays ONE currency (the settlement ccy) on both legs;
    # physical settlement would report EUR on leg 0 and USD/GBP on leg 1.
    assert set(ccy) == {"EUR"}, f"not cash-settled: currencies {set(ccy)}"


def test_converted_leg_amounts_reproject_on_an_fx_move():
    """Leg 1 is sold-currency notional divided by the FX forward -- live.

    This is the assertion that fails against the pre-fix engine (0/6 moved).
    """
    w, _, opts = make_worker()
    leg, _ = _legs(w)
    before = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    _bump_fx(w, opts, 1.10)
    after = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    moved = ~np.isclose(before, after, rtol=0, atol=1e-6)
    assert moved[leg == 1].all(), "a cash-settled converted amount was frozen"


def test_settlement_currency_leg_stays_at_the_contractual_notional():
    """Leg 0 is bought-EUR and the settlement ccy IS EUR, so fx1 == 1.0 exactly
    and the amount is the contractual BoughtAmount. Constant for a real reason,
    which is what distinguishes a correct constant from a frozen one."""
    w, _, opts = make_worker()
    leg, _ = _legs(w)
    before = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    # Straight from Input/portfolio.xml.
    assert sorted(np.round(before[leg == 0], 2)) == [4000000.0, 5000000.0, 9227833.63]
    _bump_fx(w, opts, 1.10)
    after = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    assert np.allclose(before[leg == 0], after[leg == 0], rtol=0, atol=1e-9)


def test_report_still_reconciles_after_a_market_move():
    """THE regression. A frozen amount leaves the report reconciling at t0 and
    diverging from NPV on every tick after -- so t0-only checks pass while the
    published numbers are wrong."""
    w, scope, opts = make_worker()
    assert np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE)).sum() \
        == pytest.approx(w.get_price_by_scope(scope), rel=1e-9)
    for factor in (1.10, 0.85):
        _bump_fx(w, opts, factor)
        pvb = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE))
        assert pvb.sum() == pytest.approx(w.get_price_by_scope(scope), rel=1e-9)


def test_removing_the_wrapper_did_not_move_the_price():
    """Pricing never read cf.amount, so unfreezing it must be NPV-neutral.

    Value pinned from the pre-fix build, which is the point: the fix changes the
    report and nothing else. results_.value is computed from tmpNominal/fx
    directly, on its own live path.
    """
    w, scope, _ = make_worker()
    assert w.get_price_by_scope(scope) == pytest.approx(66418.12, abs=0.01)


# ───────────────────────────────────────────────────────────────────────────
# Tape health
# ───────────────────────────────────────────────────────────────────────────

def test_nothing_was_frozen_at_record_time():
    """No active value converted to passive while recording this book.

    Guards BOTH silent failure modes at once, which is why it is worth a test of
    its own rather than a comment:

      * a frozen AMOUNT reconciles to NPV at t0 and drifts only on later ticks;
      * a frozen BRANCH replays the recorded path even when a bumped market
        should take the other one, so the adjoint flows the wrong way and the
        sensitivity is wrong while every value still looks plausible.

    Neither raises. Both are invisible to a t0 reconciliation check.

    Note AAD_PASSIVE on a genuine CONSTANT does not count here -- there is no
    live value to strip -- so this asserts "no live value was pinned", not "no
    AAD_PASSIVE appears in the engine".
    """
    w, _, _ = make_worker()
    assert w.passive_conversion_count() == 0
