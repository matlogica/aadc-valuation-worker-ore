/*
 * Minimal reproducer for LM compute block solution propagation issue.
 *
 * Pattern: input → LM solve → use solution in subsequent computation → output
 *
 * The LM solve finds parameter x such that cost(x, input) = 0.
 * Then result = f(x, input) where f uses the solved x.
 *
 * During replay with different inputs, the LM re-solves correctly (error=0),
 * but if the baked tape between the LM block and the output overwrites x,
 * the output will use the recording-time x instead of the re-solved x.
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

BOOST_AUTO_TEST_SUITE(QLLMPropagationSuite)

namespace {

// Cost function: find x such that x = target
// At solution: x = target, cost = 0
class MatchTarget : public CostFunction {
public:
    MatchTarget(Real target) : target_(target) {}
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

// Solve: find x such that x = target, return x
Real solveLM(Real target) {
    MatchTarget cf(target);
    NoConstraint constraint;
    Array init(1, 0.0);  // start from 0
    Problem prob(cf, constraint, init);
    LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
    EndCriteria ec(100, 50, 1e-8, 1e-8, 1e-8);
    lm.minimize(prob, ec);
    return prob.currentValue()[0];
}

} // anonymous namespace

/*
 * Test 1: Simple — input → LM solve → output = solved value
 * This should work (same as our existing test).
 */
BOOST_AUTO_TEST_CASE(testDirectSolution) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Test: input → LM solve → output (direct) ===");

    auto aad_funcs = std::make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    idouble a = 5.0;
    auto a_arg = a.markAsInput("a");

    // LM finds x = a
    idouble x = solveLM(a);

    // Output is the solved value directly
    auto x_res = x.markAsOutput("x");

    aad_funcs->stopRecording();

    BOOST_TEST_MESSAGE("  Block tree:");
    aadc::printBlocks(aad_funcs->getTopBlock());

    auto ws = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr(aad_funcs, ws);

    // Same input
    ws->valp(a_arg)[0] = 5.0;
    kr.forward();
    double r1 = ws->valp(x_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=5: x=" << r1 << " expected=5");
    BOOST_CHECK_CLOSE(r1, 5.0, 0.01);

    // Different input
    ws->valp(a_arg)[0] = 12.0;
    kr.forward();
    double r2 = ws->valp(x_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=12: x=" << r2 << " expected=12");
    BOOST_CHECK_CLOSE(r2, 12.0, 0.01);
}

/*
 * Test 2: Solution used in subsequent computation
 * input → LM solve (x = input) → result = x * 2 + 1 → output
 *
 * This mimics: calibrate alpha, then price swaption using alpha.
 * The "x * 2 + 1" computation is on the tape AFTER the LM block.
 * If the tape overwrites x with the recording-time value, result will be wrong.
 */
BOOST_AUTO_TEST_CASE(testSolutionUsedInSubsequentComputation) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Test: input → LM solve → use solution → output ===");

    auto aad_funcs = std::make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    idouble a = 5.0;
    auto a_arg = a.markAsInput("a");

    // LM finds x = a (like calibrating alpha from market data)
    idouble x = solveLM(a);

    // Use the solved x in subsequent computation (like pricing with calibrated alpha)
    idouble result = x * 2.0 + 1.0;

    auto result_res = result.markAsOutput("result");

    aad_funcs->stopRecording();

    BOOST_TEST_MESSAGE("  Block tree:");
    aadc::printBlocks(aad_funcs->getTopBlock());

    auto ws = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr(aad_funcs, ws);

    // Same input: a=5 → x=5 → result=11
    ws->valp(a_arg)[0] = 5.0;
    kr.forward();
    double r1 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=5: result=" << r1 << " expected=11 (5*2+1)");
    BOOST_CHECK_CLOSE(r1, 11.0, 0.01);

    // Different input: a=12 → x=12 → result=25
    ws->valp(a_arg)[0] = 12.0;
    kr.forward();
    double r2 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=12: result=" << r2 << " expected=25 (12*2+1)");
    BOOST_CHECK_CLOSE(r2, 25.0, 0.01);

    // If bug: result would be 11 (recording-time value) instead of 25
}

/*
 * Test 3: Multiple sequential LM solves, then use ALL solutions
 * input_a, input_b → LM1(x=a) → LM2(y=b) → result = x + y → output
 *
 * This mimics calibrateVolatilitiesIterative: calibrate alpha[0], alpha[1], ...,
 * then price using all alphas.
 */
BOOST_AUTO_TEST_CASE(testMultipleSolvesAllUsed) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Test: inputs → multiple LM solves → use all → output ===");

    auto aad_funcs = std::make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    idouble a = 3.0;
    idouble b = 7.0;
    auto a_arg = a.markAsInput("a");
    auto b_arg = b.markAsInput("b");

    // LM1: solve x = a
    idouble x = solveLM(a);
    // LM2: solve y = b
    idouble y = solveLM(b);

    // Use both solved values
    idouble result = x * y;  // should be a * b

    auto result_res = result.markAsOutput("result");

    aad_funcs->stopRecording();

    BOOST_TEST_MESSAGE("  Block tree:");
    aadc::printBlocks(aad_funcs->getTopBlock());

    auto ws = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr(aad_funcs, ws);

    // Same inputs: a=3,b=7 → result=21
    ws->valp(a_arg)[0] = 3.0;
    ws->valp(b_arg)[0] = 7.0;
    kr.forward();
    double r1 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=3,b=7: result=" << r1 << " expected=21");
    BOOST_CHECK_CLOSE(r1, 21.0, 0.01);

    // Different inputs: a=10,b=20 → result=200
    ws->valp(a_arg)[0] = 10.0;
    ws->valp(b_arg)[0] = 20.0;
    kr.forward();
    double r2 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=10,b=20: result=" << r2 << " expected=200");
    BOOST_CHECK_CLOSE(r2, 200.0, 0.01);

    // Reverse: d(result)/d(a) = b = 20, d(result)/d(b) = a = 10
    ws->resetDiff();
    ws->diffp(result_res)[0] = 1.0;
    kr.reverse();
    double da = ws->diffp(a_arg)[0];
    double db = ws->diffp(b_arg)[0];
    BOOST_TEST_MESSAGE("  Reverse: d/da=" << da << " expected=20, d/db=" << db << " expected=10");
    BOOST_CHECK_CLOSE(da, 20.0, 1.0);
    BOOST_CHECK_CLOSE(db, 10.0, 1.0);
}

/*
 * Test 4: Nonlinear — LM solves x^2 = input, then uses x
 * This is closer to LGM calibration where the relationship is nonlinear.
 */
BOOST_AUTO_TEST_CASE(testNonlinearSolveAndUse) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Test: nonlinear LM solve → use solution ===");

    // Cost function: find x such that x^2 = target
    class SquareRootCost : public CostFunction {
    public:
        SquareRootCost(Real target) : target_(target) {}
        Array values(const Array& x) const override {
            Array v(1);
            v[0] = x[0] * x[0] - target_;
            return v;
        }
        Real value(const Array& x) const override {
            Real d = x[0] * x[0] - target_;
            return d * d;
        }
    private:
        Real target_;
    };

    auto aad_funcs = std::make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    idouble a = 9.0;  // sqrt(9) = 3
    auto a_arg = a.markAsInput("a");

    // LM solve: find x such that x^2 = a
    SquareRootCost cf(a);
    NoConstraint constraint;
    Array init(1, 1.0);  // start from 1
    Problem prob(cf, constraint, init);
    LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
    EndCriteria ec(100, 50, 1e-8, 1e-8, 1e-8);
    lm.minimize(prob, ec);
    idouble x = prob.currentValue()[0];  // x ≈ 3

    // Use x: result = x * 10 + a  (= sqrt(a)*10 + a)
    // For a=9: result = 3*10 + 9 = 39
    idouble result = x * 10.0 + a;

    auto result_res = result.markAsOutput("result");

    aad_funcs->stopRecording();

    BOOST_TEST_MESSAGE("  Block tree:");
    aadc::printBlocks(aad_funcs->getTopBlock());

    auto ws = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr(aad_funcs, ws);

    // Same input: a=9 → x=3 → result=39
    ws->valp(a_arg)[0] = 9.0;
    kr.forward();
    double r1 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=9: result=" << r1 << " expected=39 (sqrt(9)*10+9)");
    BOOST_CHECK_CLOSE(r1, 39.0, 0.01);

    // Different input: a=25 → x=5 → result=75
    ws->valp(a_arg)[0] = 25.0;
    kr.forward();
    double r2 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=25: result=" << r2 << " expected=75 (sqrt(25)*10+25)");
    BOOST_CHECK_CLOSE(r2, 75.0, 0.01);

    // Different input: a=16 → x=4 → result=56
    ws->valp(a_arg)[0] = 16.0;
    kr.forward();
    double r3 = ws->valp(result_res)[0];
    BOOST_TEST_MESSAGE("  Replay a=16: result=" << r3 << " expected=56 (sqrt(16)*10+16)");
    BOOST_CHECK_CLOSE(r3, 56.0, 0.01);

    // If bug: result would stay at 39 (recording-time value)
}

BOOST_AUTO_TEST_SUITE_END()
