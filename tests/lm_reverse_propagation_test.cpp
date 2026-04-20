/*
 * Reproducer: LM optimizer reverse pass fails to propagate adjoint to
 * market inputs when the cost function uses a pre-computed intermediate
 * value (like SwaptionHelper::marketValue).
 *
 * Pattern A (WORKS): input → directly in cost function → LM → output
 * Pattern B (FAILS?): input → intermediate value → cost function uses intermediate → LM → output
 *
 * Pattern B mirrors ORE's LGM calibration where:
 *   vol quote → SwaptionHelper::marketValue() (computed once before LM)
 *   → CalibrationFunction::values uses marketValue in calibrationError
 *   → LM optimizer sub-block only sees the error computation, not the marketValue computation
 *
 * No ORE/QL model classes used — pure QuantLib optimization + AADC.
 */

#include <boost/test/unit_test.hpp>

#include <ql/math/optimization/levenbergmarquardt.hpp>
#include <ql/math/optimization/problem.hpp>
#include <ql/math/optimization/constraint.hpp>
#include <ql/math/solvers1d/brent.hpp>
#include <ql/types.hpp>

#include <aadc/aadc.h>
#include <aadc/idouble.h>
#include <aadc/computeblocks/KernelRunner.hpp>

#include <iostream>
#include <iomanip>
#include <cmath>

using namespace QuantLib;
using namespace std;

BOOST_AUTO_TEST_SUITE(LMReversePropagationSuite)

namespace {

// Inner Brent objective (like AnalyticLgmSwaptionEngine::yStarHelper)
struct InnerObj {
    Real alpha, rate;
    Real operator()(Real y) const {
        return y * y * y + alpha * y - rate;
    }
};

// Model price: Brent-solve inner root, compute price
Real modelPrice(Real alpha, Real rate) {
    InnerObj obj{alpha, rate};
    Brent brent;
    Real yStar = brent.solve(obj, 1e-12, Real(0.5), Real(-10.0), Real(10.0));
    return yStar * yStar + alpha * rate;
}

// ═══════════════════════════════════════════════════════════════
// Pattern A: input flows directly into cost function
// (This is what the mock LGM test does — and it WORKS)
// ═══════════════════════════════════════════════════════════════

class DirectCostFunction : public CostFunction {
public:
    DirectCostFunction(Real& alpha, Real& rate, double target)
        : alpha_(alpha), rate_(rate), target_(target) {}

    Array values(const Array& x) const override {
        alpha_ = x[0];
        Real price = modelPrice(alpha_, rate_);
        Array r(1);
        r[0] = (price - Real(target_)) / Real(target_);
        return r;
    }

    Real value(const Array& x) const override {
        Array v = values(x);
        return v[0] * v[0];
    }

private:
    Real& alpha_;
    Real& rate_;
    double target_;
};

// ═══════════════════════════════════════════════════════════════
// Pattern B: input flows through intermediate (like marketValue)
// that is computed BEFORE the LM block
// ═══════════════════════════════════════════════════════════════

class IndirectCostFunction : public CostFunction {
public:
    // marketValue is pre-computed from the input BEFORE calibration starts.
    // The cost function reads it by reference — the tape slot is outside the LM block.
    IndirectCostFunction(Real& alpha, Real& rate, Real& marketValue)
        : alpha_(alpha), rate_(rate), marketValue_(marketValue) {}

    Array values(const Array& x) const override {
        alpha_ = x[0];
        // Simple model: alpha * rate (no Brent, keeps it clean)
        Real price = alpha_ * rate_ + alpha_ * alpha_;
        Array r(1);
        r[0] = price - marketValue_;  // absolute error, not relative
        return r;
    }

    Real value(const Array& x) const override {
        Array v = values(x);
        return v[0] * v[0];
    }

private:
    Real& alpha_;
    Real& rate_;
    Real& marketValue_;
};

} // namespace

// ═══════════════════════════════════════════════════════════════
// Test A: Direct — input in cost function (should work)
// ═══════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(testDirectInputInCostFunction) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Pattern A: Input directly in cost function ===");

    double true_alpha = 0.5;
    double rate_val = 2.0;
    double target = AAD_PASSIVE(modelPrice(Real(true_alpha), Real(rate_val)));

    auto func = make_shared<aadc::AADCFunctions<__m256d>>();
    func->setOption(aadc::AADC_UseCompressedCode, 0);
    func->startRecording();

    Real rate = rate_val;
    auto rate_arg = rate.markAsInput();

    Real alpha = 0.1;

    DirectCostFunction cf(alpha, rate, target);
    NoConstraint constraint;
    Array init(1, 0.1);
    Problem prob(cf, constraint, init);
    LevenbergMarquardt lm(1e-10, 1e-10, 1e-10);
    EndCriteria ec(1000, 500, 1e-10, 1e-10, 1e-10);
    lm.minimize(prob, ec);
    alpha = prob.currentValue()[0];

    Real output = alpha * Real(1e8);
    auto output_res = output.markAsOutput();

    func->stopRecording();
    BOOST_TEST_MESSAGE("  Recording alpha=" << AAD_PASSIVE(alpha));

    auto ws = func->createWorkSpace();
    aadc::KernelRunner kr(func, ws);
    kr.top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    kr.top_context.use_prev_solution = true;

    ws->valp(rate_arg)[0] = rate_val;
    kr.forward();
    double fwd_alpha = ws->valp(output_res)[0] / 1e8;
    BOOST_TEST_MESSAGE("  Forward alpha=" << fwd_alpha);
    BOOST_CHECK_CLOSE(fwd_alpha, true_alpha, 1.0);

    ws->resetDiff();
    ws->diffp(output_res)[0] = 1.0;
    kr.reverse();
    double adj = ws->diffp(rate_arg)[0];
    BOOST_TEST_MESSAGE("  d(alpha*1e8)/d(rate) = " << adj);

    // FD
    double h = 1e-6;
    double aUp, aDn;
    for (int sign : {+1, -1}) {
        Real r = rate_val + sign * h;
        Real a = 0.1;
        DirectCostFunction cf2(a, r, target);
        NoConstraint c; Array i2(1, 0.1);
        Problem p2(cf2, c, i2);
        LevenbergMarquardt lm2; EndCriteria ec2(1000, 500, 1e-10, 1e-10, 1e-10);
        lm2.minimize(p2, ec2);
        a = p2.currentValue()[0];
        if (sign > 0) aUp = AAD_PASSIVE(a); else aDn = AAD_PASSIVE(a);
    }
    double fd = (aUp - aDn) / (2 * h) * 1e8;
    BOOST_TEST_MESSAGE("  FD d(alpha*1e8)/d(rate) = " << fd);

    if (abs(fd) > 1e-6) {
        double relErr = abs(adj - fd) / abs(fd);
        BOOST_TEST_MESSAGE("  relErr = " << relErr);
        BOOST_CHECK_SMALL(relErr, 0.05);
    }
}

// ═══════════════════════════════════════════════════════════════
// Test B: Indirect — input through intermediate pre-computation
// (Mirrors ORE pattern: vol → marketValue → calibrationError)
// ═══════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(testIndirectInputThroughIntermediate) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Pattern B: Input through pre-computed intermediate ===");

    double rate_val = 2.0;

    // Find true_alpha by solving offline: alpha*rate + alpha^2 = exp(rate*0.1)
    double true_alpha;
    {
        Real r = rate_val;
        Real mv = exp(r * Real(0.1));
        Real a = 0.1;
        IndirectCostFunction cf(a, r, mv);
        NoConstraint c; Array i(1, 0.1);
        Problem p(cf, c, i);
        LevenbergMarquardt lm; EndCriteria ec(1000, 500, 1e-10, 1e-10, 1e-10);
        lm.minimize(p, ec);
        a = p.currentValue()[0];
        true_alpha = AAD_PASSIVE(a);
    }
    BOOST_TEST_MESSAGE("  true_alpha = " << true_alpha);

    auto func = make_shared<aadc::AADCFunctions<__m256d>>();
    func->setOption(aadc::AADC_UseCompressedCode, 0);
    func->startRecording();

    Real rate = rate_val;
    auto rate_arg = rate.markAsInput();

    // Pre-compute "marketValue" from the input — BEFORE calibration.
    // This mimics SwaptionHelper::marketValue() computed from vol quote.
    // The key: marketValue depends on `rate` (tape input) but is computed OUTSIDE the LM block.
    // marketValue depends on rate through a DIFFERENT formula than modelPrice.
    // This ensures d(alpha)/d(rate) != 0: bumping rate changes marketValue
    // but modelPrice responds differently, so alpha must shift to match.
    // marketValue = exp(rate * 0.1) — a simple function of rate, no Brent
    Real marketValue = exp(rate * Real(0.1));
    BOOST_TEST_MESSAGE("  marketValue = " << AAD_PASSIVE(marketValue));

    Real alpha = 0.1;

    IndirectCostFunction cf(alpha, rate, marketValue);
    NoConstraint constraint;
    Array init(1, 0.1);
    Problem prob(cf, constraint, init);
    LevenbergMarquardt lm(1e-10, 1e-10, 1e-10);
    EndCriteria ec(1000, 500, 1e-10, 1e-10, 1e-10);
    lm.minimize(prob, ec);
    alpha = prob.currentValue()[0];

    Real output = alpha * Real(1e8);
    auto output_res = output.markAsOutput();

    func->stopRecording();
    BOOST_TEST_MESSAGE("  Recording alpha=" << AAD_PASSIVE(alpha));

    auto ws = func->createWorkSpace();
    aadc::KernelRunner kr(func, ws);
    kr.top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    kr.top_context.use_prev_solution = true;

    ws->valp(rate_arg)[0] = rate_val;
    kr.forward();
    double fwd_alpha = ws->valp(output_res)[0] / 1e8;
    BOOST_TEST_MESSAGE("  Forward alpha=" << fwd_alpha);
    BOOST_CHECK_CLOSE(fwd_alpha, true_alpha, 1.0);

    ws->resetDiff();
    ws->diffp(output_res)[0] = 1.0;
    kr.reverse();
    double adj = ws->diffp(rate_arg)[0];
    BOOST_TEST_MESSAGE("  d(alpha*1e8)/d(rate) = " << adj);

    // FD
    double h = 1e-6;
    double aUp, aDn;
    for (int sign : {+1, -1}) {
        Real r = rate_val + sign * h;
        Real mv = exp(r * Real(0.1));
        Real a = 0.1;
        IndirectCostFunction cf2(a, r, mv);
        NoConstraint c; Array i2(1, 0.1);
        Problem p2(cf2, c, i2);
        LevenbergMarquardt lm2; EndCriteria ec2(1000, 500, 1e-10, 1e-10, 1e-10);
        lm2.minimize(p2, ec2);
        a = p2.currentValue()[0];
        if (sign > 0) aUp = AAD_PASSIVE(a); else aDn = AAD_PASSIVE(a);
    }
    double fd = (aUp - aDn) / (2 * h) * 1e8;
    BOOST_TEST_MESSAGE("  FD d(alpha*1e8)/d(rate) = " << fd);

    if (abs(fd) > 1e-6) {
        double relErr = abs(adj - fd) / abs(fd);
        BOOST_TEST_MESSAGE("  relErr = " << relErr);
        BOOST_CHECK_SMALL(relErr, 0.05);
    }
}

BOOST_AUTO_TEST_SUITE_END()
