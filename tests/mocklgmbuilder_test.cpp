/*
 * Mock LGM builder test - exercises the same AADC compute block structure
 * as the real ORE LGM calibration, without ORE dependencies.
 *
 * Uses QuantLib's Brent and LevenbergMarquardt directly, which are
 * intercepted by AADCQL1DSolver and AADCLevenbergMarquardtMinimize
 * during AADC recording.
 *
 * Structure mirrors ORE's LGM builder:
 *   calibrateBootstrap (one parameter at a time)
 *     -> LM::minimize -> AADCLevenbergMarquardtMinimize
 *       -> CostFunction::values -> modelPrice
 *         -> Brent::solve -> AADCQL1DSolver
 *
 * Also includes a precheck step (modelValue before calibration)
 * like lgmbuilder.cpp:402.
 */

#include <boost/test/unit_test.hpp>

#include <ql/math/optimization/levenbergmarquardt.hpp>
#include <ql/math/optimization/problem.hpp>
#include <ql/math/optimization/constraint.hpp>
#include <ql/math/optimization/projection.hpp>
#include <ql/math/solvers1d/brent.hpp>
#include <ql/types.hpp>

#include <aadc/aadc.h>
#include <aadc/idouble.h>
#include <aadc/computeblocks/KernelRunner.hpp>

#include <cmath>
#include <iostream>
#include <iomanip>
#include <vector>

using namespace QuantLib;
using namespace std;

BOOST_AUTO_TEST_SUITE(MockLgmBuilderTestSuite)

namespace {

// ═══════════════════════════════════════════════════════════════════════
// Model price function with inner root-finding (like AnalyticLgmSwaptionEngine)
//
// Given alpha (model param) and rate (market input):
//   1. Find y* such that y*^3 + alpha * y* - rate = 0  (Brent solve)
//   2. Return: y*^2 + alpha * rate
//
// The inner Brent solve is intercepted by AADCQL1DSolver during recording.
// ═══════════════════════════════════════════════════════════════════════

struct InnerObjective {
    Real alpha, rate;
    Real operator()(Real y) const {
        return y * y * y + alpha * y - rate;
    }
};

Real modelPrice(Real alpha, Real rate) {
    InnerObjective obj{alpha, rate};
    Brent brent;
    Real yStar = brent.solve(obj, 1e-12, Real(0.5), Real(-10.0), Real(10.0));
    return yStar * yStar + alpha * rate;
}

// ═══════════════════════════════════════════════════════════════════════
// Mock model with 2 calibratable parameters
//
// Helper 0: depends on alpha1 and rate1
// Helper 1: depends on (alpha1 + alpha2) and (rate1 + rate2)
//
// This creates a dependency chain: alpha2's calibrated value depends
// on alpha1 (through the bootstrap), which in turn depends on rate1.
// ═══════════════════════════════════════════════════════════════════════

struct MockModel {
    Real alpha1, alpha2;

    Array params() const {
        Array p(2);
        p[0] = alpha1;
        p[1] = alpha2;
        return p;
    }

    void setParams(const Array& p) {
        alpha1 = p[0];
        alpha2 = p[1];
    }

    Real helperValue(Size i, const vector<Real>& rates) const {
        if (i == 0)
            return modelPrice(alpha1, rates[0]);
        else
            return modelPrice(alpha1 + alpha2, rates[0] + rates[1]);
    }
};

// ═══════════════════════════════════════════════════════════════════════
// Calibration cost function (like QuantLib's CalibrationFunction)
//
// Uses Projection to handle fixed/free parameter decomposition,
// exactly as QuantLib's CalibratedModel::calibrate() does.
// ═══════════════════════════════════════════════════════════════════════

class MockCalibFunction : public CostFunction {
public:
    MockCalibFunction(MockModel& model, Size helper,
                      const vector<Real>& rates, double target,
                      const Projection& proj)
        : model_(model), helper_(helper), rates_(rates),
          target_(target), proj_(proj) {}

    Array values(const Array& freeParams) const override {
        // Reconstruct full params (fixed + free), update model
        model_.setParams(proj_.include(freeParams));
        Real price = model_.helperValue(helper_, rates_);
        Array r(1);
        r[0] = (price - Real(target_)) / Real(target_);
        return r;
    }

    Real value(const Array& x) const override {
        Array v = values(x);
        return v[0] * v[0];
    }

private:
    MockModel& model_;
    Size helper_;
    vector<Real> rates_;
    double target_;
    Projection proj_;
};

// ═══════════════════════════════════════════════════════════════════════
// Bootstrap calibration (like calibrateVolatilitiesIterative)
//
// Calibrates one parameter at a time, using LM for each.
// During AADC recording: LM -> AADCLevenbergMarquardtMinimize,
// and inner Brent -> AADCQL1DSolver.
// ═══════════════════════════════════════════════════════════════════════

void calibrateBootstrap(MockModel& model, const vector<Real>& rates,
                        const vector<double>& targets) {
    EndCriteria ec(1000, 100, 1e-10, 1e-10, 1e-10);
    NoConstraint constraint;

    for (Size i = 0; i < 2; ++i) {
        Array prms = model.params();
        vector<bool> fix(2, true);
        fix[i] = false;  // only free parameter i
        Projection proj(prms, fix);

        MockCalibFunction costFunc(model, i, rates, targets[i], proj);
        Problem problem(costFunc, constraint, proj.project(prms));

        LevenbergMarquardt lm;
        lm.minimize(problem, ec);

        model.setParams(proj.include(problem.currentValue()));
    }
}

} // anonymous namespace

// ═══════════════════════════════════════════════════════════════════════
// Test: Mock LGM calibration with AADC recording
// ═══════════════════════════════════════════════════════════════════════

BOOST_AUTO_TEST_CASE(testMockLgmCalibration) {
    BOOST_TEST_MESSAGE("=== Mock LGM Calibration AADC Test ===");

    // True parameters and market data
    double true_alpha1 = 0.5, true_alpha2 = 0.3;
    double rate1_val = 2.0, rate2_val = 1.5;

    // Compute targets at true parameters (passive, no recording)
    double target1 = AAD_PASSIVE(modelPrice(Real(true_alpha1), Real(rate1_val)));
    double target2 = AAD_PASSIVE(modelPrice(Real(true_alpha1 + true_alpha2),
                                            Real(rate1_val + rate2_val)));

    BOOST_TEST_MESSAGE("Targets: " << fixed << setprecision(10)
                       << target1 << ", " << target2);

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Baseline (no recording)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: Baseline (no AADC) ---");

    vector<double> baseAlphas(2);
    {
        MockModel m;
        m.alpha1 = 0.1;
        m.alpha2 = 0.1;
        vector<Real> rates = {Real(rate1_val), Real(rate2_val)};

        // Precheck (like lgmbuilder.cpp:402)
        double pre1 = AAD_PASSIVE(m.helperValue(0, rates));
        double pre2 = AAD_PASSIVE(m.helperValue(1, rates));
        BOOST_TEST_MESSAGE("  Precheck: " << pre1 << ", " << pre2);

        calibrateBootstrap(m, rates, {target1, target2});
        baseAlphas[0] = AAD_PASSIVE(m.alpha1);
        baseAlphas[1] = AAD_PASSIVE(m.alpha2);
        BOOST_TEST_MESSAGE("  alpha1=" << scientific << setprecision(10) << baseAlphas[0]
                           << "  (true=" << true_alpha1 << ")");
        BOOST_TEST_MESSAGE("  alpha2=" << scientific << setprecision(10) << baseAlphas[1]
                           << "  (true=" << true_alpha2 << ")");

        BOOST_CHECK_CLOSE(baseAlphas[0], true_alpha1, 0.001);
        BOOST_CHECK_CLOSE(baseAlphas[1], true_alpha2, 0.001);
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 2: AADC Recording
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: AADC Recording ---");

    auto func = make_shared<aadc::AADCFunctions<__m256d>>();
    func->setOption(aadc::AADC_UseCompressedCode, 0);

    vector<pair<string, aadc::AADCArgument>> inputs;
    vector<pair<string, aadc::AADCResult>> outputs;
    vector<double> inputValues = {rate1_val, rate2_val};

    func->startRecording();

    Real r1 = rate1_val, r2 = rate2_val;
    inputs.push_back({"rate1", r1.markAsInput()});
    inputs.push_back({"rate2", r2.markAsInput()});

    MockModel model;
    model.alpha1 = 0.1;
    model.alpha2 = 0.1;
    vector<Real> rates = {r1, r2};

    // Precheck (like lgmbuilder.cpp:402 — triggers Brent before calibration)
    Real pre1 = model.helperValue(0, rates);
    Real pre2 = model.helperValue(1, rates);
    BOOST_TEST_MESSAGE("  Precheck: " << AAD_PASSIVE(pre1) << ", " << AAD_PASSIVE(pre2));

    // Bootstrap calibrate
    calibrateBootstrap(model, rates, {target1, target2});

    BOOST_TEST_MESSAGE("  Recording alpha1=" << scientific << setprecision(10)
                       << AAD_PASSIVE(model.alpha1));
    BOOST_TEST_MESSAGE("  Recording alpha2=" << scientific << setprecision(10)
                       << AAD_PASSIVE(model.alpha2));

    // Mark calibrated alphas as outputs
    outputs.push_back({"alpha1", model.alpha1.markAsOutput()});
    outputs.push_back({"alpha2", model.alpha2.markAsOutput()});

    func->stopRecording();

    // Stats
    {
        stringstream ss;
        func->outStats(ss, "mock-lgm");
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("Recording stats:");
        BOOST_TEST_MESSAGE(ss.str());

        auto warnings = func->getPassiveWarnings();
        BOOST_TEST_MESSAGE("Active-to-passive: " << warnings.size());
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Forward pass
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Forward Pass ---");

    auto ws = func->createWorkSpace();
    auto runner = make_shared<aadc::KernelRunner>(func, ws);
    runner->top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    runner->top_context.use_prev_solution = true;

    // Set inputs
    ws->valp(inputs[0].second)[0] = rate1_val;
    ws->valp(inputs[1].second)[0] = rate2_val;

    runner->forward();

    double fwd1 = ws->valp(outputs[0].second)[0];
    double fwd2 = ws->valp(outputs[1].second)[0];
    BOOST_TEST_MESSAGE("  Forward:  alpha1=" << scientific << setprecision(10) << fwd1
                       << "  alpha2=" << fwd2);
    BOOST_TEST_MESSAGE("  Baseline: alpha1=" << baseAlphas[0]
                       << "  alpha2=" << baseAlphas[1]);

    double rel1 = (fwd1 - baseAlphas[0]) / baseAlphas[0];
    double rel2 = (fwd2 - baseAlphas[1]) / baseAlphas[1];
    BOOST_TEST_MESSAGE("  RelDiff:  " << rel1 << "  " << rel2);

    BOOST_CHECK(isfinite(fwd1));
    BOOST_CHECK(isfinite(fwd2));

    // ═══════════════════════════════════════════════════════════════
    // Step 4: Reverse pass — per-output sensitivities
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: Reverse Pass ---");

    // Expected sensitivity structure:
    //   d(alpha1)/d(rate1) != 0  (alpha1 calibrated against rate1)
    //   d(alpha1)/d(rate2) == 0  (alpha1 doesn't depend on rate2)
    //   d(alpha2)/d(rate1) != 0  (alpha2 depends on alpha1 which depends on rate1)
    //   d(alpha2)/d(rate2) != 0  (alpha2 calibrated against rate1+rate2)

    double ad_sensi[2][2]; // [output_idx][input_idx]

    for (int outIdx = 0; outIdx < 2; ++outIdx) {
        // Reset to base, re-run forward
        ws->valp(inputs[0].second)[0] = rate1_val;
        ws->valp(inputs[1].second)[0] = rate2_val;
        runner->forward();

        ws->resetDiff();
        ws->diffp(outputs[outIdx].second)[0] = 1.0;
        runner->reverse();

        ad_sensi[outIdx][0] = ws->diffp(inputs[0].second)[0];
        ad_sensi[outIdx][1] = ws->diffp(inputs[1].second)[0];

        BOOST_TEST_MESSAGE("  d(" << outputs[outIdx].first << ")/d(rate1) = "
                           << scientific << setprecision(8) << ad_sensi[outIdx][0]);
        BOOST_TEST_MESSAGE("  d(" << outputs[outIdx].first << ")/d(rate2) = "
                           << ad_sensi[outIdx][1]);
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 5: Direct FD validation (no kernel, just calibrateBootstrap)
    //
    // The kernel FD (bump ws inputs, re-run forward) uses the
    // AADCQLOptimizerComputeBlock::forward which re-solves with
    // EndCriteria(1e-5) tolerance. With small h, solver noise
    // dominates. So we validate AD against DIRECT FD.
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 5: Direct FD Validation (no kernel) ---");

    double h = 1e-6;
    auto relErr = [](double ad, double fd) -> double {
        return abs(fd) > 1e-15 ? abs(ad - fd) / abs(fd) : abs(ad - fd);
    };

    for (int inIdx = 0; inIdx < 2; ++inIdx) {
        vector<double> bumpedRates = {rate1_val, rate2_val};

        // Bump up
        bumpedRates[inIdx] = inputValues[inIdx] + h;
        MockModel mUp;
        mUp.alpha1 = 0.1;
        mUp.alpha2 = 0.1;
        {
            vector<Real> rUp = {Real(bumpedRates[0]), Real(bumpedRates[1])};
            calibrateBootstrap(mUp, rUp, {target1, target2});
        }

        // Bump down
        bumpedRates[inIdx] = inputValues[inIdx] - h;
        MockModel mDn;
        mDn.alpha1 = 0.1;
        mDn.alpha2 = 0.1;
        {
            vector<Real> rDn = {Real(bumpedRates[0]), Real(bumpedRates[1])};
            calibrateBootstrap(mDn, rDn, {target1, target2});
        }

        double directFd1 = (AAD_PASSIVE(mUp.alpha1) - AAD_PASSIVE(mDn.alpha1)) / (2 * h);
        double directFd2 = (AAD_PASSIVE(mUp.alpha2) - AAD_PASSIVE(mDn.alpha2)) / (2 * h);

        BOOST_TEST_MESSAGE("  " << inputs[inIdx].first << ":");
        BOOST_TEST_MESSAGE("    d(alpha1): AD=" << scientific << setprecision(8)
                           << ad_sensi[0][inIdx]
                           << "  directFD=" << directFd1
                           << "  relErr=" << relErr(ad_sensi[0][inIdx], directFd1));
        BOOST_TEST_MESSAGE("    d(alpha2): AD=" << ad_sensi[1][inIdx]
                           << "  directFD=" << directFd2
                           << "  relErr=" << relErr(ad_sensi[1][inIdx], directFd2));

        if (abs(directFd1) > 1e-10) {
            BOOST_CHECK_SMALL(relErr(ad_sensi[0][inIdx], directFd1), 0.01);
        }
        if (abs(directFd2) > 1e-10) {
            BOOST_CHECK_SMALL(relErr(ad_sensi[1][inIdx], directFd2), 0.01);
        }
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Done ===");
}

BOOST_AUTO_TEST_SUITE_END()
