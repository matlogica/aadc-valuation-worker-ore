/*
 Copyright (C) 2024 Quaternion Risk Management Ltd
 All rights reserved.

 This file is part of ORE, a free-software/open-source library
 for transparent pricing and risk analysis - http://opensourcerisk.org

 ORE is free software: you can redistribute it and/or modify it
 under the terms of the Modified BSD License.  You should have received a
 copy of the license along with this program.
 The license is also available online at <http://opensourcerisk.org>

 This program is distributed on the basis that it will form a useful
 contribution to risk analytics and model standardisation, but WITHOUT
 ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 FITNESS FOR A PARTICULAR PURPOSE. See the license for more details.
*/

#include "AADCPricingWorker.hpp"
#include <aadc/idouble.h>

// ═══════════════════════════════════════════════════════════════════════════
// AADCT0LiveRiskKernel method implementations (for template compatibility)
// ═══════════════════════════════════════════════════════════════════════════

void AADCT0LiveRiskKernel::setInputValue(size_t index, double value) {
    if (index < market_inputs.size()) {
        // NG port: aadc-ng replay is SCALAR, so there is no AVX broadcast to
        // build — and since issue #330 the 1-arg erased val() is a BY-VALUE
        // read at the workspace's natural width, not an assignable reference.
        // setVal() is the write route (and the only one that notes the
        // dirty-write ledger on a partial-replay workspace).
        ws->setVal(market_inputs[index].second, value);
        values_current = false;
    }
}

std::vector<double> AADCT0LiveRiskKernel::runForward() const {
    AADCDebugStart();
    // NG port: aadc-ng issue #332 removed KernelRunner. AADCFunctions itself
    // is the canonical replay drive and is ComputeBlock-aware — it walks the
    // tape-owned block tree, so SPECIALIZED blocks still dispatch their
    // strategy — and the per-block state the runner used to hold now lives on
    // the WORKSPACE, which is why the workspace is passed per call.
    aadc_func->forward(*ws);
    values_current = true;
    AADCDebugStop();
    std::vector<double> results;
    results.reserve(trade_outputs.size());
    for (size_t i = 0; i < trade_outputs.size(); ++i) {
        double npv = ws->valp(trade_outputs[i].second)[0];
        double weight = (i < trade_weights.size()) ? trade_weights[i] : 1.0;
        results.push_back(npv * weight);
    }
    return results;
}

void AADCT0LiveRiskKernel::runReverse(const std::vector<double>& outputSeeds) {
    // PERF: the forward is a PRECONDITION, not part of the reverse. Trade-level
    // risk calls this once per trade with only the seed changing between calls,
    // so an unconditional forward re-priced the whole tape T times to produce
    // bit-identical values T-1 of those times. Measured 92x scope-risk cost on
    // a 200-trade tape (testdata/fxzero) before this guard.
    //
    // Still self-contained: a caller that never forwarded (or that wrote an
    // input since) finds the flag clear and pays for the forward here, so the
    // contract is unchanged — only the redundant repeats are gone.
    if (!values_current) {
        aadc_func->forward(*ws);
        values_current = true;
    }
    // NOT guarded: the reverse walk ACCUMULATES into the input adjoint plane,
    // so without this trade i+1's sensitivities would carry trade i's.
    ws->resetDiff();
    for (size_t i = 0; i < trade_outputs.size() && i < outputSeeds.size(); ++i) {
        double weight = (i < trade_weights.size()) ? trade_weights[i] : 1.0;
        // NG port, two changes on this line:
        //  1. A trade whose NPV came out PASSIVE (no dependence on any marked
        //     input) interns as a constants-pool c-ref, whose bank carries NO
        //     adjoint plane — diffp() hands back nullptr and writing through it
        //     segfaults. The old flat d[] array let any index address
        //     something; per-bank storage does not. Seeding such an output is
        //     a no-op anyway: nothing is downstream of a constant.
        //  2. The reverse walk is FLAG-GATED. A raw `diffp(out)[0] = seed`
        //     writes the adjoint plane but leaves the live-bit clear, so the
        //     walker treats the slot as unseeded and propagates nothing.
        //     setDiff() writes the value AND sets the bit.
        const auto& out_h = trade_outputs[i].second;
        if (!aadcNG::detail::bankHasDiff(static_cast<uint8_t>(out_h.varIdx() & 0xFu)))
            continue;
        ws->setDiff(out_h, outputSeeds[i] * weight);
    }
    aadc_func->reverse(*ws);

}

aadc_liverisk::CompileStats AADCT0LiveRiskKernel::compileKernel(int backend) {
    aadc_liverisk::CompileStats s;
    if (!aadc_func) return s;
#ifdef AADCNG_HAS_HOST_JIT_BACKEND
    const CAADNG_CompileBackend host = aadcNG::hostScalarJitBackend();
#else
    // SDK predates aadc-ng#659. Fall back to the portable C backend: always
    // present, always correct, merely slower to install. NOT to a hardcoded JIT
    // id -- those are arch-paired and the wrong one installs zero segments
    // silently.
    const CAADNG_CompileBackend host = CAADNG_Backend_CScalarF64;
#endif
    const CAADNG_CompileBackend be =
        backend < 0 ? host : static_cast<CAADNG_CompileBackend>(backend);
    auto r = aadc_func->compile(be);
    s.forward_kernels = r.forward_kernels;
    s.reverse_kernels = r.reverse_kernels;
    // CONTRACT (CommonTypes.hpp): compiled=false when nothing was installed.
    // compile() returns {0,0} WITHOUT throwing for a tape that is not stopped,
    // an unsupported backend id, or a wrong-arch JIT -- reporting success there
    // would show N kernels "compiled" with zero segments behind them.
    s.compiled = (r.forward_kernels + r.reverse_kernels) > 0;
    return s;
}

aadc_liverisk::CashflowCapabilities AADCT0LiveRiskKernel::cashflowCapabilities() const {
    aadc_liverisk::CashflowCapabilities c;
    // ORE records through real AADC, so flow amounts CAN be marked as outputs.
    // Caveat worth knowing: several QuantExt engines apply AAD_PASSIVE to their
    // own cf.amount (DiscountingFxForwardEngine among them), so for those
    // products the undiscounted amount is a record-time constant and will not
    // re-project on a tick. PV and PV-base remain live.
    //
    // Do NOT read that caveat as "flow amounts are passive". A FIXED coupon's
    // amount is passive because it IS constant (notional x rate x accrual); a
    // FLOATING coupon's amount is a function of the projection curve, has no
    // AAD_PASSIVE on its path, and does re-project every tick. testdata/irswap
    // pins both halves down -- see its README and python/test_cashflows_float.py.
    c.markableFlows = true;
    c.alwaysPresent = aadc_liverisk::HasAmount | aadc_liverisk::HasPresentValue |
                      aadc_liverisk::HasPvBase | aadc_liverisk::HasDiscountFactor |
                      aadc_liverisk::HasFxRate | aadc_liverisk::HasNotional |
                      aadc_liverisk::HasAccrualDates;
    c.backendId = "ore";
    c.backendVersion = "1";
    return c;
}

double AADCT0LiveRiskKernel::readFlowValue(size_t row, aadc_liverisk::FlowAmountField f) const {
    // THE PLUGIN SEAM. Grouping, sign splitting, weights and accumulator layout
    // live in core/CashflowBackend.hpp; this returns one number.
    //
    // No bank guard on the value read: a fully-passive output interns as a
    // bank-0 c-ref whose value ws->val() resolves from the constants pool.
    // bankHasDiff guards ADJOINTS, never values -- gating this would silently
    // turn a good constant into 0.0.
    const auto& m = cashflow_meta[row];
    const int32_t oi = m.outputIndex[static_cast<size_t>(f)];
    if (oi < 0) return m.recordingValue[static_cast<size_t>(f)];
    return ws->val(cashflow_outputs[static_cast<size_t>(oi)].second);
}

double AADCT0LiveRiskKernel::getSensitivity(size_t inputIndex) const {
    if (inputIndex < market_inputs.size()) {
        // Same null contract as runReverse: an input with no adjoint plane —
        // a passive c-ref, or a NoDiff R-bank input — has no sensitivity to
        // report, which is 0.0, not a crash.
        const auto& h = market_inputs[inputIndex].second;
        if (!aadcNG::detail::bankHasDiff(static_cast<uint8_t>(h.varIdx() & 0xFu)))
            return 0.0;
        if (const double* dp = ws->diffp(h)) return dp[0];
    }
    return 0.0;
}
