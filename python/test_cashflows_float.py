"""Floating-leg cashflows: which amounts are live on the tape, and which are not.

WHY THIS FILE EXISTS
--------------------
Every other fixture in this repo (fx, fxzero, fxbig) is 100% FxForward, and
`DiscountingFxForwardEngine` applies AAD_PASSIVE to its own `cf.amount`. So the
only thing those fixtures can demonstrate is a PASSIVE flow amount, which makes
it easy to conclude that flow amounts are passive in general. They are not.

An amount is passive for one of two quite different reasons:

  1. It is genuinely CONSTANT. A fixed coupon is notional x rate x accrual --
     all static trade data. There is nothing to differentiate and nothing to
     re-project on a tick. (aadc-ng can still mark such a value as an output --
     it gets a slot and replays the constant back. The recorder skips the slot
     as an optimisation; "passive" here means "provably constant", not
     "unmarkable".)
  2. The engine FORCED it passive with AAD_PASSIVE, as the FX forward engine
     does, even though the value could have stayed live.

A floating coupon is neither: its amount is notional x (forecast fixing +
spread) x accrual, and the forecast fixing is a function of the projection
curve. There is no AAD_PASSIVE anywhere on that path, so the amount stays live,
gets marked as an output, and is re-read from the workspace on every tick.

The `irswap` fixture exists to pin exactly that down.

WHAT THE NUMBERS MEAN
---------------------
The recorder logs, for this fixture:

    cashflow rows=51  outputs marked=136  passive (constant at record time)=17

`markField` runs three times per row (amount, PV, PV-base), so the field-slot
total is 51 x 3 = 153, and 136 + 17 = 153. The 17 passive slots are exactly the
17 FIXED-leg amount fields -- not 17 whole rows. Both assertions below check
that decomposition behaviourally rather than by parsing the log line.

A NOTE ON BUMPING
-----------------
`get_market_data()` on this fixture returns all 1.0 because sensitivity.xml sets
UseSpreadedTermStructures=true: the risk factor is a SPREAD DISCOUNT FACTOR, not
a zero rate. A parallel zero shift of dz at tenor t is therefore

    spread[i] = exp(-dz * t_i)

Adding dz to the raw vector instead perturbs a discount factor and produces
numbers that look plausible and are meaningless -- including sensitivities with
the wrong sign. `_bump_zero` below is the only correct route.
"""
import os

import numpy as np
import pytest

from aadc_ore_pricing import (
    AADCPricingWorker, CalculateOptions, CashflowDetail, FlowAmountField,
    MarketInputId, OREConfig,
)

FIXTURE = os.path.join(os.path.dirname(__file__), "..", "testdata", "irswap")

# Tenor grid of the Direct/Zero segments in Input/curveconfig.xml, in years.
TENORS = np.array([1 / 12, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0, 15.0, 20.0, 30.0])


def make_worker(ore_xml="ore.xml"):
    cwd = os.getcwd()
    os.chdir(FIXTURE)
    try:
        cfg = OREConfig()
        cfg.from_ore_xml(ore_xml)
        cfg.build()
        w = AADCPricingWorker(cfg)
        w.set_use_sim_market(True)
        w.set_continue_on_error(True)
        w.set_recorder_verbose(False)
        w.set_record_cashflows(True)          # RECORD-TIME, before add_trades
        scope = w.register_aggregation_scope("DESK")
        w.add_trades(open("Input/portfolio.xml").read(),
                     np.array([scope.value], dtype=np.int64))
        opts = CalculateOptions()
        opts.cashflow_detail = CashflowDetail.PER_FLOW
        w.calculate(opts)
        return w, scope, opts
    finally:
        os.chdir(cwd)


def _inputs(w, needle):
    names = [w.get_market_input_name(MarketInputId(int(m)))
             for m in w.get_market_input_ids()]
    return [i for i, n in enumerate(names) if needle in n]


def _bump_zero(w, opts, idx, dz):
    """Parallel zero shift of `dz` on the curve owning `idx`. See module docstring."""
    md = np.array(w.get_market_data()).copy()
    md[idx] = np.exp(-dz * TENORS)
    w.set_market_data(md)
    w.calculate(opts)


def _legs(w):
    sch = w.get_cashflow_schema()
    return np.array(sch["LegOrdinal"]), np.array(sch["FlowType"])


# ───────────────────────────────────────────────────────────────────────────
# Shape of the fixture
# ───────────────────────────────────────────────────────────────────────────

def test_fixture_has_both_a_fixed_and_a_floating_leg():
    """Guards the fixture itself: the whole point is the contrast between legs."""
    w, _, _ = make_worker()
    leg, typ = _legs(w)
    assert set(leg) == {0, 1}
    assert (leg == 0).sum() == 17          # 2Y+5Y+10Y annual fixed coupons
    assert (leg == 1).sum() == 34          # semi-annual float coupons
    # ORE distinguishes an already-fixed float coupon from a projected one.
    assert set(typ[leg == 1]) == {"Interest", "InterestProjected"}
    assert (typ == "InterestProjected").sum() == 31


# ───────────────────────────────────────────────────────────────────────────
# The actual claim: float amounts are LIVE, fixed amounts are CONSTANT
# ───────────────────────────────────────────────────────────────────────────

def test_float_amounts_reproject_on_a_forecast_curve_tick():
    """Every floating coupon amount is a marked output read back from the kernel.

    Includes the 3 first coupons, whose fixing is IMPLIED from the curve at the
    as-of date (implyTodaysFixings=Y in ore.xml) and so is live too -- an
    implied fixing is a function of the curve, not a stored constant.
    """
    w, _, opts = make_worker()
    leg, _ = _legs(w)
    before = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    _bump_zero(w, opts, _inputs(w, "EURIBOR"), 0.01)
    after = np.array(w.get_flow_values(FlowAmountField.AMOUNT))

    moved = ~np.isclose(before, after, rtol=0, atol=1e-6)
    assert moved[leg == 1].all(), "a floating coupon amount was frozen on the tape"


def test_fixed_amounts_are_constant_under_every_curve_move():
    """The 17 passive slots the recorder reports. Constant because they ARE constant."""
    w, _, opts = make_worker()
    leg, _ = _legs(w)
    before = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    for needle in ("EURIBOR", "DiscountCurve"):
        _bump_zero(w, opts, _inputs(w, needle), 0.01)
        after = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
        assert np.allclose(before[leg == 0], after[leg == 0], rtol=0, atol=1e-9)


def test_discounting_moves_every_pv_but_no_amount():
    """Separates the two columns: discounting is a PV effect, never an amount effect."""
    w, _, opts = make_worker()
    a0 = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    p0 = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))
    _bump_zero(w, opts, _inputs(w, "DiscountCurve"), 0.01)
    a1 = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    p1 = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))

    assert np.allclose(a0, a1, rtol=0, atol=1e-9), "discounting changed an amount"
    assert (~np.isclose(p0, p1, rtol=0, atol=1e-6)).all(), "a flow PV was frozen"


def test_fixed_leg_pv_is_live_even_though_its_amount_is_not():
    """A passive amount does NOT imply a passive row: PV = amount x DF, and DF is live."""
    w, _, opts = make_worker()
    leg, _ = _legs(w)
    p0 = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))
    _bump_zero(w, opts, _inputs(w, "DiscountCurve"), 0.01)
    p1 = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))
    assert (~np.isclose(p0[leg == 0], p1[leg == 0], rtol=0, atol=1e-6)).all()


# ───────────────────────────────────────────────────────────────────────────
# Against ground truth
# ───────────────────────────────────────────────────────────────────────────

def test_tape_projection_matches_a_full_rebuild():
    """The tape must re-project, not merely re-discount a frozen forward.

    Ground truth is a SECOND worker built from scratch off a market file whose
    EURIBOR quotes are already +100bp (Input/market_bump.txt), so nothing is
    replayed. Tolerance is loose on purpose: a parallel spread-DF shift and a
    re-bootstrapped linear-on-zero curve are not the same perturbation, and
    differ at second order. The point of the assertion is that the two agree to
    a fraction of a percent rather than by sign alone -- a frozen forward gets
    this wrong by more than 100%.
    """
    w, scope, opts = make_worker()
    base = w.get_price_by_scope(scope)
    _bump_zero(w, opts, _inputs(w, "EURIBOR"), 0.01)
    tape = w.get_price_by_scope(scope) - base

    w2, scope2, _ = make_worker("ore_bump.xml")
    truth = w2.get_price_by_scope(scope2) - base

    assert truth == pytest.approx(-1.198e6, rel=0.01)      # ~ -1.2M, sanity
    assert tape == pytest.approx(truth, rel=0.005)


def test_flow_pvs_still_reconcile_to_npv_after_a_forecast_tick():
    """Reconciliation is not allowed to survive by accident on a frozen tape."""
    w, scope, opts = make_worker()
    _bump_zero(w, opts, _inputs(w, "EURIBOR"), 0.01)
    pv = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))
    assert pv.sum() == pytest.approx(w.get_price_by_scope(scope), rel=1e-9)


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
