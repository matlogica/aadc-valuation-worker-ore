/*
 * Test for QuantLib LevenbergMarquardt under AADC recording.
 * Verifies that AADCLevenbergMarquardtMinimize creates compute blocks
 * that execute correctly during KernelRunner::forward() replay.
 */

#define AADC_ALLOW_TO_PASSIVE_BOOL

#include <boost/test/unit_test.hpp>

#include <aadc/idouble.h>
#include <aadc/aadc.h>
#include <aadc/computeblocks/KernelRunner.hpp>

#include <ql/math/optimization/levenbergmarquardt.hpp>
#include <ql/math/optimization/problem.hpp>
#include <ql/math/optimization/constraint.hpp>

#include <iostream>
#include <cmath>

using namespace QuantLib;

BOOST_AUTO_TEST_SUITE(QLLevenbergMarquardtAADCSuite)

namespace {

// Simple cost function: fit y = a*x + b to 3 points
// Points: (0,a), (1,a+b), (2,a+2b) — exact solution is slope=b, intercept=a
class LinearFitCostFunction : public CostFunction {
public:
    LinearFitCostFunction(Real targetA, Real targetB)
        : targetA_(targetA), targetB_(targetB) {}

    Array values(const Array& x) const override {
        // x[0] = slope, x[1] = intercept
        // Residuals: predicted - observed
        Array v(3);
        v[0] = x[1] - targetA_;                    // at t=0: intercept - a
        v[1] = (x[0] + x[1]) - (targetA_ + targetB_); // at t=1: slope+intercept - (a+b)
        v[2] = (2.0*x[0] + x[1]) - (targetA_ + 2.0*targetB_); // at t=2
        return v;
    }

    Real value(const Array& x) const override {
        Array v = values(x);
        Real sum = 0.0;
        for (Size i = 0; i < v.size(); ++i)
            sum += v[i] * v[i];
        return sum;
    }

private:
    Real targetA_, targetB_;
};

} // anonymous namespace

BOOST_AUTO_TEST_CASE(testQLLevenbergMarquardtUnderRecording) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== QL LevenbergMarquardt under AADC Recording ===");

    auto aad_funcs = std::make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    // Mark inputs
    idouble a = 3.0;
    idouble b = 2.0;
    auto a_arg = a.markAsInput("a");
    auto b_arg = b.markAsInput("b");

    // Create cost function and run LM
    LinearFitCostFunction costFunc(a, b);
    NoConstraint constraint;
    Array initial(2);
    initial[0] = 0.0;  // initial slope
    initial[1] = 0.0;  // initial intercept

    Problem problem(costFunc, constraint, initial);
    LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
    EndCriteria endCriteria(1000, 100, 1e-8, 1e-8, 1e-8);

    BOOST_TEST_MESSAGE("  isRecording before minimize: " << idouble::isRecording());
    auto ecType = lm.minimize(problem, endCriteria);
    BOOST_TEST_MESSAGE("  EndCriteria: " << (int)ecType);

    // Get solution
    Array solution = problem.currentValue();
    BOOST_TEST_MESSAGE("  Solution: slope=" << solution[0] << " intercept=" << solution[1]);

    // Result = slope + intercept = b + a
    idouble result = solution[0] + solution[1];
    auto result_res = result.markAsOutput("result");

    aad_funcs->stopRecording();

    // Print block tree
    BOOST_TEST_MESSAGE("  Block tree:");
    aadc::printBlocks(aad_funcs->getTopBlock());

    // === Replay with KernelRunner ===
    auto ws = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr(aad_funcs, ws);

    // Test 1: Same inputs as recording
    ws->valp(a_arg)[0] = 3.0;
    ws->valp(b_arg)[0] = 2.0;
    kr.forward();
    double replay_result = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay (a=3,b=2): result=" << replay_result << " expected=5.0");
    BOOST_CHECK_CLOSE(replay_result, 5.0, 0.01);

    // Test 2: Different inputs — should re-solve LM
    ws->valp(a_arg)[0] = 10.0;
    ws->valp(b_arg)[0] = 7.0;
    kr.forward();
    double replay_result2 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay (a=10,b=7): result=" << replay_result2 << " expected=17.0");
    BOOST_CHECK_CLOSE(replay_result2, 17.0, 0.01);

    // Test 3: Reverse pass — d(result)/d(a) = 1, d(result)/d(b) = 1
    ws->valp(a_arg)[0] = 3.0;
    ws->valp(b_arg)[0] = 2.0;
    kr.forward();
    ws->resetDiff();
    ws->diffp(result_res)[0] = 1.0;
    kr.reverse();
    double da = ws->diffp(a_arg)[0];
    double db = ws->diffp(b_arg)[0];
    BOOST_TEST_MESSAGE("  Reverse: d(result)/d(a)=" << da << " expected=1.0");
    BOOST_TEST_MESSAGE("  Reverse: d(result)/d(b)=" << db << " expected=1.0");
    BOOST_CHECK_CLOSE(da, 1.0, 1.0);  // 1% tolerance for IFT
    BOOST_CHECK_CLOSE(db, 1.0, 1.0);
}

BOOST_AUTO_TEST_CASE(testMultipleSequentialLMBlocks) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Multiple Sequential QL LM Blocks (mimics calibrateVolatilitiesIterative) ===");

    auto aad_funcs = std::make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    // Mark inputs — these feed into multiple sequential LM solves
    idouble a = 3.0;
    idouble b = 5.0;
    auto a_arg = a.markAsInput("a");
    auto b_arg = b.markAsInput("b");

    // Sequential LM solve 1: find x such that x = a (trivial 1D)
    {
        class MatchCostFunc : public CostFunction {
        public:
            MatchCostFunc(Real target) : target_(target) {}
            Array values(const Array& x) const override {
                Array v(1);
                v[0] = x[0] - target_;
                return v;
            }
            Real value(const Array& x) const override {
                Real d = x[0] - target_;
                return d * d;
            }
        private:
            Real target_;
        };

        MatchCostFunc cf(a);
        NoConstraint constraint;
        Array init(1, 0.0);
        Problem prob(cf, constraint, init);
        LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
        EndCriteria ec(100, 50, 1e-8, 1e-8, 1e-8);
        lm.minimize(prob, ec);
        a = prob.currentValue()[0];  // a is now the LM solution (should equal input a)
    }

    // Sequential LM solve 2: find x such that x = b
    {
        class MatchCostFunc : public CostFunction {
        public:
            MatchCostFunc(Real target) : target_(target) {}
            Array values(const Array& x) const override {
                Array v(1);
                v[0] = x[0] - target_;
                return v;
            }
            Real value(const Array& x) const override {
                Real d = x[0] - target_;
                return d * d;
            }
        private:
            Real target_;
        };

        MatchCostFunc cf(b);
        NoConstraint constraint;
        Array init(1, 0.0);
        Problem prob(cf, constraint, init);
        LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
        EndCriteria ec(100, 50, 1e-8, 1e-8, 1e-8);
        lm.minimize(prob, ec);
        b = prob.currentValue()[0];
    }

    // Sequential LM solve 3: find x such that x = a + b
    idouble target3 = a + b;
    {
        class MatchCostFunc : public CostFunction {
        public:
            MatchCostFunc(Real target) : target_(target) {}
            Array values(const Array& x) const override {
                Array v(1);
                v[0] = x[0] - target_;
                return v;
            }
            Real value(const Array& x) const override {
                Real d = x[0] - target_;
                return d * d;
            }
        private:
            Real target_;
        };

        MatchCostFunc cf(target3);
        NoConstraint constraint;
        Array init(1, 0.0);
        Problem prob(cf, constraint, init);
        LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
        EndCriteria ec(100, 50, 1e-8, 1e-8, 1e-8);
        lm.minimize(prob, ec);
        target3 = prob.currentValue()[0];
    }

    idouble result = target3;  // should be a + b = 8
    auto result_res = result.markAsOutput("result");

    aad_funcs->stopRecording();
    BOOST_TEST_MESSAGE("  Recording done, 3 sequential LM blocks");

    auto ws = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr(aad_funcs, ws);

    // Test 1: Same inputs
    ws->valp(a_arg)[0] = 3.0;
    ws->valp(b_arg)[0] = 5.0;
    kr.forward();
    double r1 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay (a=3,b=5): result=" << r1 << " expected=8.0");
    BOOST_CHECK_CLOSE(r1, 8.0, 0.01);

    // Test 2: Different inputs
    ws->valp(a_arg)[0] = 10.0;
    ws->valp(b_arg)[0] = 20.0;
    kr.forward();
    double r2 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay (a=10,b=20): result=" << r2 << " expected=30.0");
    BOOST_CHECK_CLOSE(r2, 30.0, 0.01);

    // Test 3: Reverse
    ws->valp(a_arg)[0] = 3.0;
    ws->valp(b_arg)[0] = 5.0;
    kr.forward();
    ws->resetDiff();
    ws->diffp(result_res)[0] = 1.0;
    kr.reverse();
    double da = ws->diffp(a_arg)[0];
    double db = ws->diffp(b_arg)[0];
    BOOST_TEST_MESSAGE("  Reverse: d(result)/d(a)=" << da << " d(result)/d(b)=" << db);
    BOOST_CHECK_CLOSE(da, 1.0, 1.0);
    BOOST_CHECK_CLOSE(db, 1.0, 1.0);
}

BOOST_AUTO_TEST_SUITE_END()
