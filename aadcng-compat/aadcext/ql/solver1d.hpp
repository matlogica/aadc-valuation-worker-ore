#pragma once
// =============================================================================
// aadcng-compat/aadcext/ql/solver1d.hpp
// -----------------------------------------------------------------------------
// NG PORT SHIM. Implementation of `AADCQL1DSolver<SolverType, F>`, which QL's
// `Solver1D` template dispatches to under `#ifdef AADC_QL` while recording.
// It used to live in the AADC 1.x SDK's `aadcext/` tree, which aadc-ng does
// not ship.
//
// Delegates to aadc-ng's `NewtonRootSolver` — a SPECIALIZED ComputeBlock, so
// the reverse pass produces implicit-function-theorem adjoints through the
// root rather than differentiating the iteration. xMin/xMax bracketing was
// advisory information for the 1.x solvers (Brent, Bisection, ...); NG's
// Newton does not consume a bracket.
// =============================================================================

#include <ql/errors.hpp>
#include <ql/types.hpp>
#include <aadcNG/Solvers.h>

namespace QuantLib {

template <class SolverType, class F>
inline Real AADCQL1DSolver(const F& f, Real accuracy, Real guess,
                           Real /*xMin*/, Real /*xMax*/) {
    return aadcNG::NewtonRootSolver<F, Real>(
        f, guess, AAD_PASSIVE_SAFE(accuracy), /*max_iter=*/100);
}

}  // namespace QuantLib
