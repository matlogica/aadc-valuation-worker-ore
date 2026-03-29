# AADC Integration Requests for ORE/QuantLib

## 1. Port Null<Real> comparison operators to QuantLib level-1 branch

**File:** `QuantLib/ql/utilities/null.hpp`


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

---

## 4. ~~QuantLib should be a proper git submodule in POREAADC~~ (RESOLVED)

**Fixed in:** `8ce8cdcdc` — "Convert QuantLib to submodule pointing to PQLOREAADC"
QL submodule checked out at `cdd1f05` (level2).

**Severity:** Workflow bug

**Problem:**

QuantLib is committed as a regular directory (`040000 tree`) inside POREAADC,
despite `.gitmodules` declaring it as a submodule. There is no `QuantLib/.git`
pointer — the AADC conversion pipeline produces ORE+QL as a single flat repo.

Evidence from `pore/323b2e4f0-aadc-level2` @ `73115301b`:

```
$ git ls-tree HEAD QuantLib | head -1
040000 tree a120e3b061aa9a97cbcbe3c771160faecc967cdf  QuantLib

# Expected for a submodule:
# 160000 commit <sha>  QuantLib
```

The QL source is produced separately in PQLOREAADC with its own branch structure
(`pore/323b2e4f0/c33fcd03bce-aadc-level2`), but since QL is inlined in ORE,
there is no link between the two.

**Impact:**

1. **Dangerous footgun:** Any `git` command run from inside `QuantLib/` silently
   operates on the ORE repo. Running `git remote set-url`, `git fetch`, or
   `git remote prune` from `QuantLib/` modifies ORE's remotes and refs. This
   already caused a production incident where ORE's origin was accidentally
   changed to PQLOREAADC and all ORE remote refs were pruned.

2. **No independent QL update:** Cannot `git submodule update --remote` to pull
   new QL changes. Must wait for the full ORE conversion pipeline to rerun.

3. **Workaround tax:** We maintain a second remote (`ql` → PQLOREAADC) inside
   the ORE repo and a custom `update-ore-ql.sh` script to track QL state. This
   is fragile and confusing.

4. **Stale .gitmodules:** The `.gitmodules` entry for QuantLib is misleading —
   it promises a submodule that doesn't exist, and `git submodule` commands fail
   silently.

**Requested fix:**

The AADC conversion pipeline should produce POREAADC with QuantLib as a proper
`160000 commit` submodule entry pointing to the corresponding PQLOREAADC branch:

```
# In POREAADC, QuantLib should appear as:
160000 commit <sha-from-PQLOREAADC>  QuantLib

# .gitmodules should point to PQLOREAADC:
[submodule "QuantLib"]
    path = QuantLib
    url = git@matlogica.com:PQLOREAADC
    branch = pore/323b2e4f0/c33fcd03bce-aadc-level2
```

This would allow standard `git submodule update` and eliminate the QL/ORE
remote confusion entirely.

**Current workaround:**

```bash
# Inside 3rdparty/ORE:
git remote add ql git@matlogica.com:PQLOREAADC  # one-time setup
git fetch ql                                     # fetch QL refs
# Or use: ./update-ore-ql.sh from project root
```
