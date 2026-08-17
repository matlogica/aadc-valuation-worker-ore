# `irswap` — EUR interest-rate swaps with a floating leg

Three EUR vanilla swaps (receive fixed / pay EURIBOR-6M), 2Y / 5Y / 10Y, as of
2016-02-05. Both curves are built **directly from quoted zero rates**
(`Direct`/`Zero` segments), so there is no instrument bootstrap and no
root-solver block on the tape — the same construction the `fxzero` fixture uses.

## Why it exists

`fx`, `fxzero` and `fxbig` are 100% `FxForward`, and
`DiscountingFxForwardEngine` applies `AAD_PASSIVE` to its own `cf.amount`
(`discountingfxforwardengine.cpp:127-132`). So those fixtures can only ever
demonstrate a **passive** flow amount, which makes it easy to conclude that flow
amounts are passive in general. They are not.

An amount is passive for one of two different reasons:

1. **It is genuinely constant.** A fixed coupon is notional × rate × accrual —
   static trade data. Nothing to differentiate, nothing to re-project. aadc-ng
   *can* still mark such a value as an output (it gets a slot and replays the
   constant straight back, verified on SDK 2.3.0); the recorder skips the slot
   as an optimisation. "Passive" here means **provably constant**, never
   **unmarkable**.
2. **The engine forced it**, via `AAD_PASSIVE`, even though the value could have
   stayed live. This is what the FX forward engine does.

A floating coupon is neither. Its amount is notional × (forecast fixing +
spread) × accrual, the forecast fixing comes off the projection curve, and there
is no `AAD_PASSIVE` anywhere on that path — so the amount stays live, is marked
as an output, and is re-read from the workspace on every tick.

## What the recorder reports here

```
cashflow rows=51  outputs marked=136  passive (constant at record time)=17
```

`markField` runs three times per row (amount, PV, PV-base), so the field-slot
total is 51 × 3 = 153, and 136 + 17 = 153. **The 17 passive slots are the 17
fixed-leg amount fields — not 17 whole rows.** Every fixed coupon's *PV* is
still live, because PV = amount × DF and the discount factor is live.

Measured response (see `python/test_cashflows_float.py`):

| bump +100bp | leg | rows | amount moved | PV moved |
|---|---|---:|---:|---:|
| forecast (`EUR-EURIBOR-6M`) | 0 fixed | 17 | 0 | **0** |
| forecast (`EUR-EURIBOR-6M`) | 1 float | 34 | 34 | 34 |
| discount (`EUR-ZERO`) | 0 fixed | 17 | 0 | 17 |
| discount (`EUR-ZERO`) | 1 float | 34 | 0 | 34 |

Read it by column:

* **amount moved** — only the float leg, and only on the *forecast* curve.
  Discounting never changes an amount, on either leg.
* **PV moved** — every row moves on the *discount* curve, fixed leg included,
  because PV = amount × DF and DF is always live.

The one zero that looks alarming and is not: **fixed-leg PV under a forecast
bump.** That is curve independence, not a frozen row — a fixed coupon discounts
off `EUR-ZERO` and never touches `EUR-EURIBOR-6M`. It is *bitwise* identical, not
merely within tolerance, which is the sharper statement: strict independence
rather than a small number rounded away.

Float **amounts** are likewise unmoved by the discount bump. That is a property
of this **multi-curve** fixture — the projected fixing comes off the forecast
curve alone. Under single-curve discounting the forward would move too.

The float leg splits 3 / 31 by flow type: three `Interest` rows (the first coupon
of each swap, whose fixing `implyTodaysFixings=Y` implies *from the curve*, so it
is live like any projected one) and 31 `InterestProjected`.

The three `Interest` rows on the floating leg are the first coupon of each swap.
`implyTodaysFixings=Y` implies that fixing *from the curve*, so it is a function
of market data and stays live like any projected one.

## Bumping this fixture correctly

`sensitivity.xml` sets `UseSpreadedTermStructures=true`, so every entry of
`get_market_data()` reads **1.0**: the risk factor is a *spread discount factor*,
not a zero rate. A parallel zero shift of `dz` at tenor `t` is

```python
spread[i] = np.exp(-dz * tenor_years[i])
```

Adding `dz` to the raw vector instead perturbs a discount factor. That produces
numbers which look plausible and are meaningless — it reports the forecast
sensitivity of this portfolio as **+214k when the true value is −1.198M**, i.e.
the wrong sign. `_bump_zero()` in the test file is the only correct route.

## Ground truth

`ore_bump.xml` + `Input/market_bump.txt` are the same fixture with the EURIBOR
quotes already +100bp, for building a second worker from scratch and comparing
against replay without reusing a tape. Tape replay and full rebuild agree to
~0.1% (−1,197,061 vs −1,198,431); the residual is the second-order difference
between a parallel spread-DF shift and a re-bootstrapped linear-on-zero curve.

## Running

```bash
export LD_LIBRARY_PATH=<aadc-ng-sdk>/lib:/opt/boost/lib
PYTHONPATH=build/python python3 -m pytest python/test_cashflows_float.py -q
```

## Checking the tape is honest: `passive_conversion_count()`

The report rests on one invariant — an amount is a live function of the market,
and a branch on an active value is not frozen at record time. Both failures are
**silent**: a frozen amount reconciles to NPV at t0 and drifts only on later
ticks; a frozen branch replays the recorded path under a bumped market, so the
adjoint flows the wrong way and the sensitivity is wrong while every value still
looks plausible.

```python
w.passive_conversion_count()      # 0 on this fixture
w.passive_conversion_locations()  # file:line:col, kind, count — empty when clean
```

**`irswap` and `fxcash` report zero. `fxzero` reports one, deliberately.**

```
discountingfxforwardengine.cpp:193:0  kind=5  count=200
```

`kind=5` is `IBOOL2BOOL` — a frozen *branch* — and `count=200` is once per trade;
**warnings aggregate per SITE**, so 1 means one location, never one conversion.
The site is the ISDA AANA/GRID notional alignment, where `fxfwd` is live so
`AAD_BRANCH` pins an active comparison that an ordinary FX move flips.

It is **not silenced**, and that is a decision rather than an omission.
`AAD_PASSIVE_SAFE` was tried and reverted: it expands to `extractPassiveSafe()`,
which returns the same `.val` and freezes the same branch, differing only in not
*recording* the warning. Since `FxForward::notional()` / `notionalCurrency()` read
these keys back and BA-CVA, SMRC, SIMM and the NPV report consume them, that
would delete the audit trail on a field feeding regulatory capital while leaving
the staleness. The real fix changes what is reported — see the call-site comment.

⚠️ **A zero count is necessary, not sufficient.** It counts only conversions
routed through `extractPassiveValue`. Code that reads `.val` directly is
invisible to it — `aadc::sign()` in the QuantLib shim does exactly that, so it
freezes a branch inside `blackFormula` and SABR without ever appearing here.

Note also a count of 0 does **not** mean `AAD_PASSIVE` is absent from the engine.
It means nothing *live* was audited-stripped; wrapping a genuine constant emits
nothing, because there is no sensitivity to lose.

`python/test_cashflows.py` pins the count at exactly 1 AND names the site, so a
*new* frozen branch anywhere in the recording still fails a test.

