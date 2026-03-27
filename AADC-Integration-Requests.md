# AADC Integration Requests for ORE/QuantLib

## 1. Port Null<Real> comparison operators to QuantLib level-2 branch

**Branch:** `pore/323b2e4f0/c33fcd03bce-aadc-level2` (QuantLib)

**File:** `QuantLib/ql/utilities/null.hpp`

**Reference (old working version):**
`/opt/dimach/dev/LiveRiskGraph/migration/LiveRiskBermsT0/workdir/AADC-Demo/install/include/ql/utilities/null.hpp`

**Problem:**
Without AADC-specific Null comparison operators, `x == Null<Real>()` where `Real = idouble` goes through `idouble::operator==` returning `ibool`, which triggers `CAAD_iVarExtractPassiveBool` on every implicit `ibool → bool` conversion. The vol probe test shows 5536 ibool conversions per recording — all from Null comparisons.

The old working build had these operators but they were not ported to the current level-2 branch.

**Missing patch (add after the `Null` class closing brace, inside `#else` block, before `#endif`):**

```cpp
#ifdef AADC_QL
    inline bool operator == (const Real& x, const Null<Real>&) {
        return x.val == Real(Null<Real>()).val;
    }
    inline bool operator != (const Real& x, const Null<Real>&) {
        return x.val != Real(Null<Real>()).val;
    }
    inline bool operator == (const Null<Real>&, const Real& x) {
        return x.val == Real(Null<Real>()).val;
    }
    inline bool operator != (const Null<Real>&, const Real& x) {
        return x.val != Real(Null<Real>()).val;
    }
    inline bool operator != (const QuantLib::BigNatural& x, const Null<Real>&) {
        return x != Real(Null<Real>()).val;
    }
#endif
```

**How it works:**
- Accesses `idouble::val` directly to get the passive double value
- `Real(Null<Real>()).val` constructs an idouble from the Null conversion operator (gets `float::max`), then extracts `.val`
- Returns plain `bool` — no `ibool`, no AADC warning, no tape interaction
- This is safe because Null comparisons are validation checks, not computation

**Impact:**
- Eliminates 5536 ibool→bool warnings per vol probe recording
- Once added, ~887 `AAD_PASSIVE(x == Null<Real>())` wrappers across ORE/QuantLib/QuantExt can be removed
- Makes the AADC passive extraction report clean for identifying real tape breaks

---

## 2. AAD_PASSIVE_SAFE macro (Feature Request)

See `AADC-FEATURE-REQUEST.md` for details.

**Summary:** Add `AAD_PASSIVE_SAFE()` to the AADC SDK for silent passive extraction of metadata values (I/O, logging, registry storage) without triggering warnings or counting. Currently defined locally in `ql/types.hpp` as `inline double AAD_PASSIVE_SAFE(const idouble& x) { return x.val; }`.

---

## 3. Remove unnecessary AAD_PASSIVE from buildZeroCurve/buildDiscountCurve

**Branch:** `pore/323b2e4f0-aadc-level2` (ORE)

**File:** `OREData/ored/marketdata/yieldcurve.cpp`

**Lines 1228, 1238 (buildZeroCurve) and 1496, 1515 (buildDiscountCurve):**

```cpp
// OLD (unnecessary double AAD_PASSIVE):
data[zeroQuotes[i]->date()] = AAD_PASSIVE(AAD_PASSIVE(zeroQuotes[i]->quote()->value()));

// NEW (data is map<Date, Rate> where Rate = idouble — no extraction needed):
data[zeroQuotes[i]->date()] = zeroQuotes[i]->quote()->value();
```

**Why:** The `data` map stores `Rate` = `idouble`. The quote value is already `idouble`. No passive extraction needed — the tracked value should flow through to the curve construction. The `AAD_PASSIVE` was breaking the tape connection unnecessarily.

**Already applied locally** — needs to be ported to the ORE branch.
