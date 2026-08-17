"""LiveRisk valuation-worker demo: large linear FX portfolio.

Prices a 2000-trade FxForward book through the aadc-ng valuation worker and
compares its ADJOINT risk against ORE's own BUMP-AND-REVALUE risk, factor by
factor. `set_use_sim_market(True)` is what makes the two comparable: it records
through AADCScenarioSimMarket so the kernel's inputs are ORE's own risk-factor
buckets rather than raw per-date discount factors.
"""
import csv, os, sys, time, collections
import aadc_ore_pricing as m

t0 = time.time()
cfg = m.OREConfig(); cfg.from_ore_xml("ore-sensi.xml"); cfg.build()
w = m.AADCPricingWorker(cfg)
w.set_use_sim_market(True)          # ORE-bucket risk factors
w.set_recorder_verbose(False)
t_cfg = time.time() - t0

xml = open("Input/portfolio_big.xml").read()
t0 = time.time(); ids = w.add_trades(xml); t_add = time.time() - t0

o = m.CalculateOptions(); o.compute_risk = True; o.trade_level_risk = False
t0 = time.time(); w.calculate(o); t_rec = time.time() - t0

# replay-only timing (kernel already recorded)
t0 = time.time(); w.calculate(o); t_replay = time.time() - t0

prices = w.get_prices()
total  = float(sum(prices))
print(f"trades           : {len(ids)}")
print(f"config+build     : {t_cfg:.2f}s")
print(f"add_trades       : {t_add:.2f}s")
print(f"record+calc      : {t_rec:.2f}s")
print(f"replay calc      : {t_replay:.3f}s")
print(f"portfolio NPV    : {total:,.2f}")
print(f"market inputs    : {w.get_market_input_count()}")

# aggregate adjoint risk per factor, over the default scope (whole portfolio)
scope = w.get_default_scope_id()
sids  = w.get_sensitivity_ids_for_scope(scope)
vals  = w.get_scope_sensitivity_values(scope)
adj = {}
for sid, v in zip(sids, vals):
    adj[w.get_sensitivity_name(m.SensitivityId(int(sid)))] = float(v)

# ---- convert RAW adjoints to ORE's reported delta convention --------------
# The worker differentiates w.r.t. SimMarket spread quotes (base 1.0). ORE
# reports the P&L of ITS configured shift. Same formulas as the C++ writer
# (ORESensitivityCsvWriter::computeDelta):
#   IR : delta = adjoint * (exp(-shift * t) - 1)   -- DF-space -> 1bp zero-rate
#   FX : delta = adjoint * shift                   -- relative spot shift
# Without this the two sides are simply in different units.
import datetime
ASOF = datetime.date(2016, 2, 5)
TENORS = ["6M","1Y","2Y","3Y","5Y","7Y","10Y","15Y","20Y"]   # from Input/sensitivity.xml
IR_SHIFT, FX_SHIFT = 1e-4, 1e-2
def tenor_years(lbl):
    # EXACT calendar pillar date, then ACT/365 -- an approximate t propagates
    # straight into delta (delta ~ adjoint * shift * t), and on the 6M pillar a
    # 0.3% error in t showed up as a 0.55% apparent risk mismatch.
    n, unit = int(lbl[:-1]), lbl[-1]
    y, mo = ASOF.year, ASOF.month
    if unit == "M": mo += n
    else:           y  += n
    y += (mo - 1) // 12; mo = (mo - 1) % 12 + 1
    d = datetime.date(y, mo, ASOF.day)
    return (d - ASOF).days / 365.0
TT = {i: tenor_years(t) for i, t in enumerate(TENORS)}

import math
delta = {}
for k, a in adj.items():
    p = k.split('/')
    if p[0] == "DiscountCurve":
        delta[k] = a * (math.exp(-IR_SHIFT * TT[int(p[2])]) - 1.0)
    elif p[0] == "FXSpot":
        delta[k] = a * FX_SHIFT
    else:
        delta[k] = a
with open("adjoint_risk.csv", "w") as f:
    wcsv = csv.writer(f); wcsv.writerow(["Factor", "RawAdjoint", "DeltaOREConvention"])
    for k in sorted(adj): wcsv.writerow([k, "%.10g" % adj[k], "%.10g" % delta[k]])
print(f"factors reported : {len(adj)}  -> adjoint_risk.csv (raw + ORE-convention delta)")
