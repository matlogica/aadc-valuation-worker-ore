# AADC Feature Request: AAD_PASSIVE_SAFE — Silent Passive Extraction

## Problem

When integrating AADC with QuantLib/ORE, many validation checks extract passive values from `idouble`/`ibool` (e.g., `SimpleQuote::isValid()`, `Instrument::isExpired()`). These are not used in computation — they only control branching for validation purposes.

Currently, these trigger `CAAD_iVarExtractPassive` / `CAAD_iVarExtractPassiveBool` which:
1. Counts them as "active-to-passive conversions" in the recording statistics
2. Makes it hard to distinguish harmless validation checks from actual tape-breaking extractions
3. In the VolProbe test, 2 out of 2 reported conversions are from `SimpleQuote::isValid()` — masking any real issues

## Proposed Solution

Add `AAD_PASSIVE_SAFE()` to the AADC SDK as a first-class API:

```cpp
// Silent passive extraction — no warning, no counting
// Use for validation checks where the value is not used in computation
inline double AAD_PASSIVE_SAFE(const idouble& x) { return x.val; }
inline bool AAD_PASSIVE_SAFE(const ibool& x) { return x.val; }
```

### Key Differences from `AAD_PASSIVE`

| Aspect | `AAD_PASSIVE` | `AAD_PASSIVE_SAFE` |
|--------|---------------|---------------------|
| Calls `CAAD_iVarExtractPassive` | Yes | No |
| Counted in statistics | Yes | No |
| Triggers `CAAD_BreakOnActive` | Yes | No |
| Use case | Extract value when tape connection not needed | Validation checks (isValid, isExpired, etc.) |
| Safety | Reports potential tape break | Silent — user asserts this is safe |

### Current Workaround

We defined `AAD_PASSIVE_SAFE` in `ql/types.hpp` as inline functions accessing `.val` directly:

```cpp
inline double AAD_PASSIVE_SAFE(const idouble& x) { return x.val; }
inline bool AAD_PASSIVE_SAFE(const ibool& x) { return x.val; }
```

This works but:
- Accesses `.val` directly which is implementation-dependent
- Should be part of the official AADC API for portability
- Should be documented as the correct way to handle validation checks

### Use Cases in QuantLib/ORE

1. **`SimpleQuote::isValid()`** — `value_ != Null<Real>()` returns ibool, needs bool
2. **`Instrument::isExpired()`** — date comparison returns ibool
3. **`QL_REQUIRE` / `QL_ENSURE` conditions** — validation macros that branch on ibool
4. **`LazyObject::calculated_`** — flag checks during caching
5. **Array bounds checks** — index validation in interpolation code

### Impact

In our ORE integration:
- VolProbe test: 2 conversions → 0 with `AAD_PASSIVE_SAFE`
- AlphaProbe test: 57986 conversions (mix of real issues and validation noise)
- Having clean 0-conversion baselines makes it easy to spot real tape breaks

## Additional Request: `AADC_QL_REQUIRE_HELPER`

The `QL_REQUIRE` macro needs special handling for AADC. Currently we define `AADC_QL_REQUIRE_HELPER` in `types.hpp` which:
- Returns `bool(AAD_PASSIVE(c))` when not recording
- Returns `true` when the condition is random (during recording, skip validation)
- Returns `c.val` for non-random ibool

This should be an official AADC SDK helper, possibly as:
```cpp
namespace aadc {
    // Safe bool extraction for validation macros during recording
    inline bool require_helper(const ibool& c);
}
```
