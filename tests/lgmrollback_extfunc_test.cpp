/*
 * Isolated test for LgmConvolutionSolver2::rollback() AADC external function.
 *
 * Creates a standalone LGM model, records a single rollback into an AADC
 * kernel, marks LGM alpha/kappa as inputs, and validates AAD sensitivities
 * against finite differences. Tests both regular recording and ext func mode.
 */

#include <boost/test/unit_test.hpp>

#include <qle/models/irlgm1fpiecewiseconstantparametrization.hpp>
#include <qle/models/lgm.hpp>
#include <qle/models/lgmconvolutionsolver2.hpp>
#include <qle/math/randomvariable.hpp>

#include <ql/termstructures/yield/flatforward.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <ql/currencies/europe.hpp>
#include <ql/math/array.hpp>
#include <ql/settings.hpp>

#include <aadc/aadc.h>
#include <aadc/idouble.h>
#include <aadc/computeblocks/KernelRunner.hpp>

#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>

using namespace QuantLib;
using namespace QuantExt;
using namespace std;

BOOST_AUTO_TEST_SUITE(LgmRollbackExtFuncSuite)

namespace {

// Shared test setup: creates LGM model, solver, records rollback, validates AAD vs FD.
// Returns {tapeStats, numOps} for performance comparison.
struct RollbackTestResult {
    string tapeStats;
    double recordingTimeMs;
    double forwardTimeMs;
    double reverseTimeMs;
    int numInputs;
    int passCount;
    int failCount;
    double worstRelErr;
};

RollbackTestResult runRollbackAADvsFD(bool useExtFunc, const string& label) {
    RollbackTestResult result{};

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== " << label << " (useExtFunc=" << (useExtFunc ? "true" : "false") << ") ===");

    // Set the ext func flag
    LgmConvolutionSolver2::useAADCExtFunc = useExtFunc;

    // --- Setup LGM model ---
    Date asof(15, January, 2025);
    Settings::instance().evaluationDate() = asof;

    auto yts = QuantLib::ext::make_shared<FlatForward>(
        asof, 0.03, Actual365Fixed());
    Handle<YieldTermStructure> ytsHandle(yts);

    // Single constant alpha and kappa (simplest case)
    Array alphaTimes(0);       // no step times
    Array alphaValues(1, 0.01); // single alpha = 0.01
    Array kappaTimes(0);
    Array kappaValues(1, 0.02); // single kappa = 0.02

    auto parametrization = QuantLib::ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
        EURCurrency(), ytsHandle, alphaTimes, alphaValues, kappaTimes, kappaValues);
    auto model = QuantLib::ext::make_shared<LinearGaussMarkovModel>(parametrization);

    // Grid params
    Real sy = 7.0, sx = 7.0;
    Size ny = 16, nx = 16;
    LgmConvolutionSolver2 solver(model, sy, ny, sx, nx);
    Size gridSize = solver.gridSize();
    BOOST_TEST_MESSAGE("  Grid size: " << gridSize);

    // --- AADC Recording ---
    auto t_rec_start = chrono::high_resolution_clock::now();

    auto aad_funcs = make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    // Mark raw alpha and kappa parameters as AADC inputs.
    // Re-set each param during recording so the new idouble gets a tracked variable index.
    auto alphaParam = parametrization->parameter(0);
    auto kappaParam = parametrization->parameter(1);

    vector<aadc::AADCArgument> inputArgs;
    vector<string> inputNames;
    vector<double> inputRecValues;

    // Pattern: read value → create tracked idouble → markAsInput → setParam back
    // (same pattern as AADCLoader::markQuoteIfRecording)
    for (Size i = 0; i < alphaParam->size(); ++i) {
        Real val = alphaParam->params()[i];  // copy creates tracked idouble during recording
        double recVal = AAD_PASSIVE(val);
        auto arg = val.markAsInput("alpha_raw", i);
        alphaParam->setParam(i, val);  // set tracked idouble back into parametrization
        inputArgs.push_back(arg);
        inputNames.push_back("alpha_raw[" + to_string(i) + "]");
        inputRecValues.push_back(recVal);
        BOOST_TEST_MESSAGE("    alpha_raw[" << i << "]: val=" << recVal
                           << " argIdx=" << arg.getIndex());
    }

    for (Size i = 0; i < kappaParam->size(); ++i) {
        Real val = kappaParam->params()[i];
        double recVal = AAD_PASSIVE(val);
        auto arg = val.markAsInput("kappa_raw", i);
        kappaParam->setParam(i, val);
        inputArgs.push_back(arg);
        inputNames.push_back("kappa_raw[" + to_string(i) + "]");
        inputRecValues.push_back(recVal);
        BOOST_TEST_MESSAGE("    kappa_raw[" << i << "]: val=" << recVal
                           << " argIdx=" << arg.getIndex());
    }

    result.numInputs = static_cast<int>(inputArgs.size());
    BOOST_TEST_MESSAGE("  Inputs: " << result.numInputs
                       << " (alpha_raw: " << alphaParam->size()
                       << ", kappa_raw: " << kappaParam->size() << ")");

    // Must call update() AFTER markAsInput to recompute cached integrals
    // using now-tracked parameter values
    parametrization->update();

    // Build payoff grid: max(x, 0) at t1 (swaption-like)
    Real t1 = 5.0, t0 = 2.0;
    RandomVariable x = solver.stateGrid(t1);
    RandomVariable payoff(gridSize);
    for (Size k = 0; k < gridSize; ++k) {
        Real xk = x[k];
        payoff.set(k, (AAD_PASSIVE(xk) > 0.0) ? xk : Real(0.0));
    }

    // Rollback
    RandomVariable rolled = solver.rollback(payoff, t1, t0);

    // Sum grid to get scalar output
    Real price = 0.0;
    for (Size k = 0; k < gridSize; ++k)
        price += rolled[k];
    auto outputRef = price.markAsOutput("price");

    aad_funcs->stopRecording();

    auto t_rec_end = chrono::high_resolution_clock::now();
    result.recordingTimeMs = chrono::duration<double, milli>(t_rec_end - t_rec_start).count();
    BOOST_TEST_MESSAGE("  Recording time: " << fixed << setprecision(1) << result.recordingTimeMs << " ms");

    // Tape stats
    {
        stringstream ss;
        aad_funcs->outStats(ss, (label + ":").c_str());
        result.tapeStats = ss.str();
        // Print each line
        istringstream iss(result.tapeStats);
        string line;
        while (getline(iss, line)) {
            BOOST_TEST_MESSAGE("  " << line);
        }
    }

    // --- Build workspace and kernel runner ---
    auto ws = aad_funcs->createWorkSpace();
    auto kernel_runner = make_shared<aadc::KernelRunner>(aad_funcs, ws);
    kernel_runner->top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;

    // Set recording values
    for (size_t i = 0; i < inputArgs.size(); ++i)
        ws->valp(inputArgs[i])[0] = inputRecValues[i];

    // --- Forward pass ---
    auto t_fwd_start = chrono::high_resolution_clock::now();
    kernel_runner->forward();
    auto t_fwd_end = chrono::high_resolution_clock::now();
    result.forwardTimeMs = chrono::duration<double, milli>(t_fwd_end - t_fwd_start).count();

    double basePrice = ws->valp(outputRef)[0];
    BOOST_TEST_MESSAGE("  Base price: " << scientific << setprecision(10) << basePrice);
    BOOST_CHECK_MESSAGE(basePrice != 0.0, "Price should be non-zero");
    BOOST_CHECK_MESSAGE(isfinite(basePrice), "Price should be finite");

    // --- Reverse pass ---
    auto t_rev_start = chrono::high_resolution_clock::now();
    ws->resetDiff();
    ws->diffp(outputRef)[0] = 1.0;
    kernel_runner->forward();
    kernel_runner->reverse();
    auto t_rev_end = chrono::high_resolution_clock::now();
    result.reverseTimeMs = chrono::duration<double, milli>(t_rev_end - t_rev_start).count();

    // Collect AAD sensitivities
    vector<double> aadSens(inputArgs.size());
    for (size_t i = 0; i < inputArgs.size(); ++i)
        aadSens[i] = ws->diffp(inputArgs[i])[0];

    BOOST_TEST_MESSAGE("  Forward time: " << fixed << setprecision(3) << result.forwardTimeMs << " ms");
    BOOST_TEST_MESSAGE("  Reverse time: " << fixed << setprecision(3) << result.reverseTimeMs << " ms");

    // --- FD validation ---
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  --- FD Validation ---");

    double bump = 1e-5;
    result.passCount = 0;
    result.failCount = 0;
    result.worstRelErr = 0.0;

    for (size_t i = 0; i < inputArgs.size(); ++i) {
        double baseVal = inputRecValues[i];

        // Bump up
        for (size_t j = 0; j < inputArgs.size(); ++j)
            ws->valp(inputArgs[j])[0] = inputRecValues[j];
        ws->valp(inputArgs[i])[0] = baseVal + bump;
        kernel_runner->forward();
        double upPrice = ws->valp(outputRef)[0];

        // Bump down
        for (size_t j = 0; j < inputArgs.size(); ++j)
            ws->valp(inputArgs[j])[0] = inputRecValues[j];
        ws->valp(inputArgs[i])[0] = baseVal - bump;
        kernel_runner->forward();
        double downPrice = ws->valp(outputRef)[0];

        double fdSens = (upPrice - downPrice) / (2.0 * bump);
        double absErr = abs(aadSens[i] - fdSens);
        double denom = max(abs(fdSens), abs(aadSens[i]));
        double relErr = (denom > 1e-15) ? absErr / denom : absErr;

        bool pass = (relErr < 0.05) || (absErr < 1e-10);
        if (pass)
            result.passCount++;
        else
            result.failCount++;
        result.worstRelErr = max(result.worstRelErr, relErr);

        BOOST_TEST_MESSAGE("  " << setw(20) << left << inputNames[i]
                           << " AAD=" << scientific << setprecision(6) << aadSens[i]
                           << " FD=" << fdSens
                           << " relErr=" << fixed << setprecision(4) << relErr
                           << (pass ? "" : "  *** FAIL"));

        BOOST_CHECK_MESSAGE(pass,
            inputNames[i] << ": AAD=" << aadSens[i] << " FD=" << fdSens << " relErr=" << relErr);
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Results: " << result.passCount << " pass, " << result.failCount << " fail"
                       << ", worst relErr=" << scientific << setprecision(4) << result.worstRelErr);

    // Restore recording values
    for (size_t j = 0; j < inputArgs.size(); ++j)
        ws->valp(inputArgs[j])[0] = inputRecValues[j];

    // Reset flag
    LgmConvolutionSolver2::useAADCExtFunc = false;

    return result;
}

// Chained rollback test: multiple rollbacks with multiple alpha/kappa steps.
// Exposes zeta reverse pass issues that single-rollback test misses.
RollbackTestResult runChainedRollbackAADvsFD(bool useExtFunc, const string& label, bool useDirect = false) {
    RollbackTestResult result{};

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== " << label << " (useExtFunc=" << (useExtFunc ? "true" : "false") << ") ===");

    LgmConvolutionSolver2::useAADCExtFunc = useExtFunc;

    // --- Setup LGM model with multiple alpha/kappa steps ---
    Date asof(15, January, 2025);
    Settings::instance().evaluationDate() = asof;

    auto yts = QuantLib::ext::make_shared<FlatForward>(
        asof, 0.03, Actual365Fixed());
    Handle<YieldTermStructure> ytsHandle(yts);

    // Multiple alpha steps: alpha changes at t=3 and t=7
    // zeta(t) = integral of alpha^2, so:
    //   zeta(2) depends on alpha[0] only
    //   zeta(5) depends on alpha[0] and alpha[1]
    //   zeta(10) depends on alpha[0], alpha[1], and alpha[2]
    Array alphaTimes(2);
    alphaTimes[0] = 3.0;
    alphaTimes[1] = 7.0;
    Array alphaValues(3);
    alphaValues[0] = 0.01;
    alphaValues[1] = 0.015;
    alphaValues[2] = 0.008;

    // Multiple kappa steps
    Array kappaTimes(1);
    kappaTimes[0] = 5.0;
    Array kappaValues(2);
    kappaValues[0] = 0.02;
    kappaValues[1] = 0.03;

    auto parametrization = QuantLib::ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
        EURCurrency(), ytsHandle, alphaTimes, alphaValues, kappaTimes, kappaValues);
    auto model = QuantLib::ext::make_shared<LinearGaussMarkovModel>(parametrization);

    Real sy = 7.0, sx = 7.0;
    Size ny = 16, nx = 16;
    LgmConvolutionSolver2 solver(model, sy, ny, sx, nx);
    Size gridSize = solver.gridSize();
    BOOST_TEST_MESSAGE("  Grid size: " << gridSize);

    // Rollback times: payoff at t3, rollback to t2, t1, t0
    // This creates 3 chained rollback calls (like a 3-exercise Bermudan)
    Real t3 = 10.0, t2 = 7.0, t1 = 4.0, t0 = 1.0;

    // --- AADC Recording ---
    auto t_rec_start = chrono::high_resolution_clock::now();

    auto aad_funcs = make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    auto alphaParam = parametrization->parameter(0);
    auto kappaParam = parametrization->parameter(1);

    vector<aadc::AADCArgument> inputArgs;
    vector<string> inputNames;
    vector<double> inputRecValues;

    for (Size i = 0; i < alphaParam->size(); ++i) {
        Real val = alphaParam->params()[i];
        double recVal = AAD_PASSIVE(val);
        auto arg = val.markAsInput("alpha_raw", i);
        alphaParam->setParam(i, val);
        inputArgs.push_back(arg);
        inputNames.push_back("alpha_raw[" + to_string(i) + "]");
        inputRecValues.push_back(recVal);
        BOOST_TEST_MESSAGE("    alpha_raw[" << i << "]: val=" << recVal);
    }

    for (Size i = 0; i < kappaParam->size(); ++i) {
        Real val = kappaParam->params()[i];
        double recVal = AAD_PASSIVE(val);
        auto arg = val.markAsInput("kappa_raw", i);
        kappaParam->setParam(i, val);
        inputArgs.push_back(arg);
        inputNames.push_back("kappa_raw[" + to_string(i) + "]");
        inputRecValues.push_back(recVal);
        BOOST_TEST_MESSAGE("    kappa_raw[" << i << "]: val=" << recVal);
    }

    result.numInputs = static_cast<int>(inputArgs.size());
    BOOST_TEST_MESSAGE("  Inputs: " << result.numInputs
                       << " (alpha_raw: " << alphaParam->size()
                       << ", kappa_raw: " << kappaParam->size() << ")");

    parametrization->update();

    // Build payoff at t3
    RandomVariable x = solver.stateGrid(t3);
    RandomVariable payoff(gridSize);
    for (Size k = 0; k < gridSize; ++k) {
        Real xk = x[k];
        payoff.set(k, (AAD_PASSIVE(xk) > 0.0) ? xk : Real(0.0));
    }

    // Chain 3 rollbacks: t3 → t2 → t1 → t0
    BOOST_TEST_MESSAGE("  Rollback chain: t3=" << t3 << " → t2=" << t2
                       << " → t1=" << t1 << " → t0=" << t0);
    RandomVariable v1 = solver.rollback(payoff, t3, t2);
    RandomVariable v2 = solver.rollback(v1, t2, t1);
    RandomVariable v3 = solver.rollback(v2, t1, t0);

    // Sum grid to get scalar output
    Real price = 0.0;
    for (Size k = 0; k < gridSize; ++k)
        price += v3[k];
    auto outputRef = price.markAsOutput("price");

    aad_funcs->stopRecording();

    auto t_rec_end = chrono::high_resolution_clock::now();
    result.recordingTimeMs = chrono::duration<double, milli>(t_rec_end - t_rec_start).count();
    BOOST_TEST_MESSAGE("  Recording time: " << fixed << setprecision(1) << result.recordingTimeMs << " ms");

    {
        stringstream ss;
        aad_funcs->outStats(ss, (label + ":").c_str());
        result.tapeStats = ss.str();
        istringstream iss(result.tapeStats);
        string line;
        while (getline(iss, line))
            BOOST_TEST_MESSAGE("  " << line);
    }

    // --- Build workspace and kernel runner ---
    auto ws = aad_funcs->createWorkSpace();
    shared_ptr<aadc::KernelRunner> kernel_runner;
    if (!useDirect) {
        kernel_runner = make_shared<aadc::KernelRunner>(aad_funcs, ws);
        kernel_runner->top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    }

    for (size_t i = 0; i < inputArgs.size(); ++i)
        ws->valp(inputArgs[i])[0] = inputRecValues[i];

    // Lambda for forward/reverse to switch between KernelRunner and direct
    auto doForward = [&]() {
        if (useDirect) aad_funcs->forward(*ws);
        else kernel_runner->forward();
    };
    auto doReverse = [&]() {
        if (useDirect) aad_funcs->reverse(*ws);
        else kernel_runner->reverse();
    };

    BOOST_TEST_MESSAGE("  Mode: " << (useDirect ? "Direct (interpreted)" : "KernelRunner (compiled)"));

    // --- Forward pass ---
    auto t_fwd_start = chrono::high_resolution_clock::now();
    doForward();
    auto t_fwd_end = chrono::high_resolution_clock::now();
    result.forwardTimeMs = chrono::duration<double, milli>(t_fwd_end - t_fwd_start).count();

    double basePrice = ws->valp(outputRef)[0];
    BOOST_TEST_MESSAGE("  Base price: " << scientific << setprecision(10) << basePrice);
    BOOST_CHECK_MESSAGE(basePrice != 0.0, "Price should be non-zero");
    BOOST_CHECK_MESSAGE(isfinite(basePrice), "Price should be finite");

    // --- Reverse pass ---
    auto t_rev_start = chrono::high_resolution_clock::now();
    ws->resetDiff();
    ws->diffp(outputRef)[0] = 1.0;
    if (!useDirect) doForward();  // KernelRunner needs forward before reverse
    doReverse();
    auto t_rev_end = chrono::high_resolution_clock::now();
    result.reverseTimeMs = chrono::duration<double, milli>(t_rev_end - t_rev_start).count();

    vector<double> aadSens(inputArgs.size());
    for (size_t i = 0; i < inputArgs.size(); ++i)
        aadSens[i] = ws->diffp(inputArgs[i])[0];

    BOOST_TEST_MESSAGE("  Forward time: " << fixed << setprecision(3) << result.forwardTimeMs << " ms");
    BOOST_TEST_MESSAGE("  Reverse time: " << fixed << setprecision(3) << result.reverseTimeMs << " ms");

    // --- FD validation ---
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  --- FD Validation ---");

    double bump = 1e-5;
    result.passCount = 0;
    result.failCount = 0;
    result.worstRelErr = 0.0;

    for (size_t i = 0; i < inputArgs.size(); ++i) {
        double baseVal = inputRecValues[i];

        for (size_t j = 0; j < inputArgs.size(); ++j)
            ws->valp(inputArgs[j])[0] = inputRecValues[j];
        ws->valp(inputArgs[i])[0] = baseVal + bump;
        doForward();
        double upPrice = ws->valp(outputRef)[0];

        for (size_t j = 0; j < inputArgs.size(); ++j)
            ws->valp(inputArgs[j])[0] = inputRecValues[j];
        ws->valp(inputArgs[i])[0] = baseVal - bump;
        doForward();
        double downPrice = ws->valp(outputRef)[0];

        double fdSens = (upPrice - downPrice) / (2.0 * bump);
        double absErr = abs(aadSens[i] - fdSens);
        double denom = max(abs(fdSens), abs(aadSens[i]));
        double relErr = (denom > 1e-15) ? absErr / denom : absErr;

        bool pass = (relErr < 0.05) || (absErr < 1e-10);
        if (pass)
            result.passCount++;
        else
            result.failCount++;
        result.worstRelErr = max(result.worstRelErr, relErr);

        BOOST_TEST_MESSAGE("  " << setw(20) << left << inputNames[i]
                           << " AAD=" << scientific << setprecision(6) << aadSens[i]
                           << " FD=" << fdSens
                           << " relErr=" << fixed << setprecision(4) << relErr
                           << (pass ? "" : "  *** FAIL"));

        BOOST_CHECK_MESSAGE(pass,
            inputNames[i] << ": AAD=" << aadSens[i] << " FD=" << fdSens << " relErr=" << relErr);
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Results: " << result.passCount << " pass, " << result.failCount << " fail"
                       << ", worst relErr=" << scientific << setprecision(4) << result.worstRelErr);

    for (size_t j = 0; j < inputArgs.size(); ++j)
        ws->valp(inputArgs[j])[0] = inputRecValues[j];

    LgmConvolutionSolver2::useAADCExtFunc = false;

    return result;
}

} // anonymous namespace

// Test 1: Regular recording (ext func disabled) — validates the test harness
BOOST_AUTO_TEST_CASE(testRollbackAADvsFD_RegularRecording) {
    auto result = runRollbackAADvsFD(false, "RegularRecording");
    BOOST_CHECK_EQUAL(result.failCount, 0);
}

// Test 2: Ext func enabled — validates LgmRollbackExtFunc reverse pass
BOOST_AUTO_TEST_CASE(testRollbackAADvsFD_ExtFuncEnabled) {
    auto result = runRollbackAADvsFD(true, "ExtFuncEnabled");
    BOOST_CHECK_EQUAL(result.failCount, 0);
}

// Test 3: Performance comparison
BOOST_AUTO_TEST_CASE(testRollbackPerformance) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Performance Comparison ===");

    auto regular = runRollbackAADvsFD(false, "Perf_Regular");
    auto extfunc = runRollbackAADvsFD(true, "Perf_ExtFunc");

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Summary ===");
    BOOST_TEST_MESSAGE("  Recording:  regular=" << fixed << setprecision(1) << regular.recordingTimeMs
                       << " ms,  extfunc=" << extfunc.recordingTimeMs << " ms");
    BOOST_TEST_MESSAGE("  Forward:    regular=" << setprecision(3) << regular.forwardTimeMs
                       << " ms,  extfunc=" << extfunc.forwardTimeMs << " ms");
    BOOST_TEST_MESSAGE("  Reverse:    regular=" << setprecision(3) << regular.reverseTimeMs
                       << " ms,  extfunc=" << extfunc.reverseTimeMs << " ms");
    BOOST_TEST_MESSAGE("  Accuracy:   regular worst=" << scientific << setprecision(4) << regular.worstRelErr
                       << ",  extfunc worst=" << extfunc.worstRelErr);

    // Both must pass
    BOOST_CHECK_EQUAL(regular.failCount, 0);
    BOOST_CHECK_EQUAL(extfunc.failCount, 0);
}

// Test 4: Chained rollback, regular recording — validates chained test harness
BOOST_AUTO_TEST_CASE(testChainedRollbackAADvsFD_Regular) {
    auto result = runChainedRollbackAADvsFD(false, "ChainedRegular");
    BOOST_CHECK_EQUAL(result.failCount, 0);
}

// Test 5: Chained rollback, ext func — exposes zeta reverse pass issues
BOOST_AUTO_TEST_CASE(testChainedRollbackAADvsFD_ExtFunc) {
    auto result = runChainedRollbackAADvsFD(true, "ChainedExtFunc");
    BOOST_CHECK_EQUAL(result.failCount, 0);
}

// Test 6: Minimal diagnostic — does addDiff propagate through intermediate variables?
// Tests: x (input) → y = 2*x (tape) → z = rollback(v, sigma=y) (ext func) → check dz/dx
BOOST_AUTO_TEST_CASE(testExtFuncIntermediateAdjointPropagation) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== ExtFunc Intermediate Adjoint Propagation Diagnostic ===");

    // Use a single rollback with sigma computed from input x:
    //   x = alpha_raw (marked as input)
    //   sigma = sqrt(zeta(t1)) which depends on alpha_raw
    //   rollback uses sigma internally
    // With ext func ON:  sigma enters ext func, ext func computes d/d_sigma,
    //                     addDiff should propagate back through sqrt(zeta) to alpha
    // With ext func OFF: sigma is used on tape directly, AAD handles chain rule

    // We already have these tests, but let me add a focused diagnostic that
    // prints the adjoint at sigma's tape address after reverse to see if it's nonzero.

    LgmConvolutionSolver2::useAADCExtFunc = true;

    Date asof(15, January, 2025);
    Settings::instance().evaluationDate() = asof;

    auto yts = QuantLib::ext::make_shared<FlatForward>(asof, 0.03, Actual365Fixed());
    Handle<YieldTermStructure> ytsHandle(yts);

    Array alphaTimes(0);
    Array alphaValues(1, 0.01);
    Array kappaTimes(0);
    Array kappaValues(1, 0.02);

    auto parametrization = QuantLib::ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
        EURCurrency(), ytsHandle, alphaTimes, alphaValues, kappaTimes, kappaValues);
    auto model = QuantLib::ext::make_shared<LinearGaussMarkovModel>(parametrization);

    Real sy = 7.0, sx = 7.0;
    Size ny = 16, nx = 16;
    LgmConvolutionSolver2 solver(model, sy, ny, sx, nx);
    Size gridSize = solver.gridSize();

    auto aad_funcs = make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    auto alphaParam = parametrization->parameter(0);
    Real val = alphaParam->params()[0];
    double recVal = AAD_PASSIVE(val);
    auto alphaArg = val.markAsInput("alpha_raw", 0);
    alphaParam->setParam(0, val);
    parametrization->update();

    // Compute sigma = sqrt(zeta(t1)) — this is the tape chain from alpha to sigma
    Real t1 = 5.0, t0 = 2.0;  // t0>0 to use non-t0 path in ext func
    Real zeta_t1 = model->parametrization()->zeta(t1);
    Real sigma = std::sqrt(zeta_t1);
    BOOST_TEST_MESSAGE("  zeta_t1 = " << AAD_PASSIVE(zeta_t1));
    BOOST_TEST_MESSAGE("  sigma = " << AAD_PASSIVE(sigma));

    // Mark sigma as an additional output to check its adjoint
    auto sigmaOutputArg = sigma.markAsOutput("sigma_debug");
    BOOST_TEST_MESSAGE("  sigma output addr = " << sigmaOutputArg.getIndex());

    // Build payoff
    RandomVariable x = solver.stateGrid(t1);
    RandomVariable payoff(gridSize);
    for (Size k = 0; k < gridSize; ++k) {
        Real xk = x[k];
        payoff.set(k, (AAD_PASSIVE(xk) > 0.0) ? xk : Real(0.0));
    }

    // Rollback with ext func
    RandomVariable rolled = solver.rollback(payoff, t1, t0);

    Real price = 0.0;
    for (Size k = 0; k < gridSize; ++k)
        price += rolled[k];
    auto outputRef = price.markAsOutput("price");

    aad_funcs->stopRecording();

    auto ws = aad_funcs->createWorkSpace();
    auto kernel_runner = make_shared<aadc::KernelRunner>(aad_funcs, ws);
    kernel_runner->top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;

    ws->valp(alphaArg)[0] = recVal;

    // Forward
    kernel_runner->forward();
    double basePrice = ws->valp(outputRef)[0];
    double sigmaFwd = ws->valp(sigmaOutputArg)[0];
    BOOST_TEST_MESSAGE("  Forward price = " << scientific << setprecision(10) << basePrice);
    BOOST_TEST_MESSAGE("  Forward sigma = " << sigmaFwd);

    // Reverse: seed price, check alpha adjoint
    kernel_runner->forward();
    ws->resetDiff();
    ws->diffp(outputRef)[0] = 1.0;
    kernel_runner->reverse();

    double alphaAdj = ws->diffp(alphaArg)[0];
    double sigmaAdj = ws->diffp(sigmaOutputArg)[0];
    BOOST_TEST_MESSAGE("  d(price)/d(alpha_raw) via AAD = " << alphaAdj);
    BOOST_TEST_MESSAGE("  d(price)/d(sigma) via AAD = " << sigmaAdj);

    // Now do it the other way: seed sigma instead of price
    kernel_runner->forward();
    ws->resetDiff();
    ws->diffp(sigmaOutputArg)[0] = 1.0;
    kernel_runner->reverse();

    double alphaAdjViaSigma = ws->diffp(alphaArg)[0];
    BOOST_TEST_MESSAGE("  d(sigma)/d(alpha_raw) via AAD = " << alphaAdjViaSigma);

    // FD check: bump alpha, check price change
    ws->valp(alphaArg)[0] = recVal + 1e-5;
    kernel_runner->forward();
    double upPrice = ws->valp(outputRef)[0];
    ws->valp(alphaArg)[0] = recVal - 1e-5;
    kernel_runner->forward();
    double downPrice = ws->valp(outputRef)[0];
    double fdAlpha = (upPrice - downPrice) / (2e-5);
    BOOST_TEST_MESSAGE("  d(price)/d(alpha_raw) via FD = " << fdAlpha);

    double relErr = abs(alphaAdj - fdAlpha) / max(abs(fdAlpha), abs(alphaAdj));
    BOOST_TEST_MESSAGE("  relErr = " << relErr);

    // Also check: is sigma adjoint connected to alpha?
    // If sigma is marked as output AND computed from alpha on tape,
    // then d(sigma)/d(alpha) should be nonzero
    BOOST_TEST_MESSAGE("  d(sigma)/d(alpha) should be nonzero: " << alphaAdjViaSigma);
    BOOST_CHECK_MESSAGE(abs(alphaAdjViaSigma) > 1e-10,
        "d(sigma)/d(alpha) should be nonzero but got " << alphaAdjViaSigma);

    ws->valp(alphaArg)[0] = recVal;
    LgmConvolutionSolver2::useAADCExtFunc = false;
}

// Test 5b: Chained rollback, ext func, direct (interpreted) reverse — tests if the
// AADC interpreted reverse handles ext func scalar adjoint propagation correctly
BOOST_AUTO_TEST_CASE(testChainedRollbackAADvsFD_ExtFunc_Direct) {
    auto result = runChainedRollbackAADvsFD(true, "ChainedExtFunc_Direct", true);
    BOOST_CHECK_EQUAL(result.failCount, 0);
}

namespace {
struct SimpleSquareExtFunc : public aadc::ConstStateExtFunc {
    aadc::ExtFuncInScalarParam in_y;
    aadc::ExtFuncOutScalarParam out_z;
    bool is_any_random_, is_any_diff_;

    mutable double fwd_y_[4] = {};

    SimpleSquareExtFunc(idouble& z, idouble& y)
        : in_y(y)
    {
        is_any_random_ = in_y.is_random;
        is_any_diff_ = in_y.is_diff;

        idouble::pauseRecording();
        z = y.val * y.val;
        idouble::resumeRecording();

        out_z.bind(z, is_any_random_, is_any_diff_);
    }

    template<typename mmType>
    void forward(mmType* v) const {
        if (!is_any_random_) return;
        for (int avxi = 0; avxi < this->numAVX(v); ++avxi) {
            aadc::ExtFuncInScalarParamValue yv;
            yv.setValue(in_y, v, avxi);
            fwd_y_[avxi] = yv.val;
            aadc::ExtFuncOutScalarParamValue res;
            res.val = yv.val * yv.val;
            res.setValue(out_z, v, avxi);
        }
    }

    template<class mmType>
    void reverse(const mmType* v, mmType* d) const {
        if (!is_any_diff_) return;
        for (int avxi = 0; avxi < this->numAVX(v, d); ++avxi) {
            double d_out = out_z.getDiff(d, avxi);
            double dy = 2.0 * fwd_y_[avxi];  // dz/dy = 2*y
            in_y.addDiff(d, avxi, d_out * dy);
        }
    }
};
} // anonymous namespace

// Test 7: Pure AADC diagnostic — verify addDiff propagates for intermediate variables
// No LGM, no ORE. Just: x → y=2*x → ext_func(y) → check dz/dx
BOOST_AUTO_TEST_CASE(testPureAADCExtFuncPropagation) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Pure AADC ExtFunc Propagation Test ===");

    auto aad_funcs = make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->startRecording();

    // x is marked as input
    idouble x = 3.0;
    auto x_arg = x.markAsInput("x");

    // y = 2*x (intermediate computation, on tape)
    idouble y = x * 2.0;
    BOOST_TEST_MESSAGE("  x.val = " << x.val << " y.val = " << y.val);

    // Mark y as output for diagnosis
    auto y_output = y.markAsOutput("y_debug");

    // z = y^2 via ext func
    idouble z;
    auto ext = std::make_shared<SimpleSquareExtFunc>(z, y);
    aadc::addConstStateExtFunction(ext);

    BOOST_TEST_MESSAGE("  z.val = " << z.val);

    auto z_output = z.markAsOutput("z");

    aad_funcs->stopRecording();

    auto ws = aad_funcs->createWorkSpace();

    // Test with BOTH KernelRunner and direct aad_funcs calls
    // Method 1: KernelRunner
    auto kr = make_shared<aadc::KernelRunner>(aad_funcs, ws);
    kr->top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;

    ws->valp(x_arg)[0] = 3.0;

    kr->forward();
    double z_fwd = ws->valp(z_output)[0];
    double y_fwd = ws->valp(y_output)[0];
    BOOST_TEST_MESSAGE("  Forward: y = " << y_fwd << " z = " << z_fwd);
    BOOST_CHECK_CLOSE(z_fwd, 36.0, 1e-10);

    kr->forward();
    ws->resetDiff();
    ws->diffp(z_output)[0] = 1.0;
    kr->reverse();

    double dx_kr = ws->diffp(x_arg)[0];
    double dy_kr = ws->diffp(y_output)[0];
    BOOST_TEST_MESSAGE("  [KernelRunner] d(z)/d(x) = " << dx_kr << " (expected 24)");
    BOOST_TEST_MESSAGE("  [KernelRunner] d(z)/d(y) = " << dy_kr << " (expected 12)");

    // Method 2: Direct aad_funcs calls (like AADC TestDriver)
    ws->setVal(x_arg, 3.0);
    aad_funcs->forward(*ws);
    z_fwd = ws->valp(z_output)[0];
    y_fwd = ws->valp(y_output)[0];
    BOOST_TEST_MESSAGE("  [Direct] Forward: y = " << y_fwd << " z = " << z_fwd);

    ws->resetDiff();
    ws->diffp(z_output)[0] = 1.0;
    aad_funcs->reverse(*ws);

    double dx_direct = ws->diffp(x_arg)[0];
    double dy_direct = ws->diffp(y_output)[0];
    BOOST_TEST_MESSAGE("  [Direct] d(z)/d(x) = " << dx_direct << " (expected 24)");
    BOOST_TEST_MESSAGE("  [Direct] d(z)/d(y) = " << dy_direct << " (expected 12)");

    // FD check
    ws->valp(x_arg)[0] = 3.0 + 1e-7;
    kr->forward();
    double z_up = ws->valp(z_output)[0];
    ws->valp(x_arg)[0] = 3.0 - 1e-7;
    kr->forward();
    double z_down = ws->valp(z_output)[0];
    double fd = (z_up - z_down) / (2e-7);
    double dx = dx_kr;  // use kr result for final check
    BOOST_TEST_MESSAGE("  FD: d(z)/d(x) = " << fd);

    BOOST_CHECK_CLOSE(dx, 24.0, 0.01);
    BOOST_CHECK_CLOSE(dx, fd, 0.001);
}

BOOST_AUTO_TEST_SUITE_END()
