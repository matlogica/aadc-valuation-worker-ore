#pragma once
// =============================================================================
// aadcng-compat/aadcext/ql/levenbergmarquardt.hpp
// -----------------------------------------------------------------------------
// NG PORT SHIM. Implementation of `AADCLevenbergMarquardtMinimize<Problem,
// EndCriteria>`, which QL's `LevenbergMarquardt::minimize` dispatches to under
// `#ifdef AADC_QL` while recording. It used to live in the AADC 1.x SDK's
// `aadcext/` tree, which aadc-ng does not ship.
//
// Delegates to aadc-ng's `LMOptimize` — a SPECIALIZED ComputeBlock, so the
// reverse pass gets implicit-function-theorem adjoints through the calibrated
// parameters instead of differentiating the LM iteration itself. The QL
// `Problem` / `CostFunction` / `EndCriteria` triple is adapted to the aadc-ng
// `LMOptimize(residuals, params_initial, num_residuals, xtol, max_iter)` entry.
//
// `num_residuals = -1` (auto-derive) is deliberate: probing NY up front with an
// out-of-scope `P.costFunction().values(initX)` call emits tape ops in the
// PARENT segment that capture model state before it has been aliased to
// LMOptimize's freshly marked `x` slots, which replays as garbage for stacked
// calibrations. Letting LMOptimize derive NY from its first in-scope evaluation
// leaves no stray ops.
//
// Returns `EndCriteria::StationaryFunctionValue` on success — LMOptimize
// asserts on non-convergent outcomes, and QL callers only test "did this
// terminate". Threading NG's status codes through to QL's end-criteria enum is
// a possible future refinement.
// =============================================================================

#include <ql/errors.hpp>
#include <ql/math/array.hpp>
#include <ql/math/optimization/endcriteria.hpp>
#include <ql/math/optimization/problem.hpp>
#include <aadcNG/lm.h>

#include <vector>

namespace QuantLib {

template <class Problem_t, class EndCriteria_t>
inline EndCriteria::Type AADCLevenbergMarquardtMinimize(
    Problem_t& P, const EndCriteria_t& ec)
{
    // Copy the initial params out of the QL Problem. Each Real (idoubleNG)
    // copy-ctor emits an Assign op, so the LMOptimize input slots stay linked
    // back to the caller's params rather than becoming fresh disconnected
    // slots — never re-mark a variable that is already tape-bound.
    const Array& initX = P.currentValue();
    const std::size_t NX = initX.size();

    std::vector<idoubleNG> params_initial;
    params_initial.reserve(NX);
    for (std::size_t i = 0; i < NX; ++i)
        params_initial.push_back(initX[i]);

    // Wrap P.costFunction().values() with the signature LMOptimize expects.
    // Array <-> vector<idoubleNG> conversion is element-wise copy; Real is an
    // idoubleNG alias here, so the copies preserve AD slot linkage.
    auto residualsFn = [&P](const std::vector<idoubleNG>& x) {
        const std::size_t nx = x.size();
        Array qx(nx);
        for (std::size_t i = 0; i < nx; ++i) qx[i] = x[i];
        Array qy = P.costFunction().values(qx);
        std::vector<idoubleNG> y;
        y.reserve(qy.size());
        for (std::size_t i = 0; i < qy.size(); ++i) y.push_back(qy[i]);
        return y;
    };

    // QL expresses tolerances per-EndCriteria-instance; LM uses xtol plus a max
    // iteration count. functionEpsilon() is the closest analog to xtol for QL
    // calibration; maxIterations() maps directly.
    const double xtol     = AAD_PASSIVE_SAFE(ec.functionEpsilon());
    const int    max_iter = static_cast<int>(ec.maxIterations());

    auto solution = aadcNG::LMOptimize(residualsFn, params_initial,
                                       /*num_residuals=*/-1,  // auto-derive
                                       xtol, max_iter);

    // Write the optimised params back so downstream QL code reading
    // prob.currentValue()[i] sees Reals bound to the LM block's output slots,
    // matching the non-AADC path.
    Array result(NX);
    for (std::size_t i = 0; i < NX; ++i) result[i] = solution[i];
    P.setCurrentValue(result);

    return EndCriteria::StationaryFunctionValue;
}

}  // namespace QuantLib
