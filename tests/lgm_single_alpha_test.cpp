/*
 * Standalone minimal LGM alpha calibration test — 1 swaption helper, 1 alpha.
 *
 * Uses real ORE/QL classes (LGM model, IrLgm1fParametrization, SwaptionHelper,
 * AnalyticLgmSwaptionEngine, CalibratedModel::calibrate) but constructs
 * everything directly — no OREConfig, no market data files.
 *
 * Purpose: reproduce the QuantLibOptimizer forward-replay failure with the
 * hardcoded 1e-5 convergence threshold, using real ORE calibration code.
 *
 * Structure (identical to real ORE LGM calibration):
 *   LM::minimize → AADCLevenbergMarquardtMinimize
 *     → CalibrationFunction::values → SwaptionHelper::calibrationError
 *       → AnalyticLgmSwaptionEngine::calculate
 *         → Brent::solve(yStarHelper) → AADCQL1DSolver
 */

#include <boost/test/unit_test.hpp>

#include <ql/currencies/europe.hpp>
#include <ql/indexes/ibor/euribor.hpp>
#include <ql/math/optimization/levenbergmarquardt.hpp>
#include <ql/models/shortrate/calibrationhelpers/swaptionhelper.hpp>
#include <ql/termstructures/yield/flatforward.hpp>
#include <ql/time/calendars/target.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <ql/quotes/simplequote.hpp>

#include <qle/models/lgm.hpp>
#include <qle/models/irlgm1fpiecewiseconstantparametrization.hpp>
#include <qle/pricingengines/analyticlgmswaptionengine.hpp>

#include <aadc/aadc.h>
#include <aadc/idouble.h>
#include <aadc/computeblocks/KernelRunner.hpp>
#include <aadcext/ql/levenbergmarquardt.hpp>
#include <aadcext/ql/solver1d.hpp>
#include <ql/AADCTask.hpp>

#include <iostream>
#include <iomanip>

using namespace QuantLib;
using namespace QuantExt;
using namespace std;

BOOST_AUTO_TEST_SUITE(LgmSingleAlphaSuite)

BOOST_AUTO_TEST_CASE(testSingleAlphaCalibrationReplay) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Single-Alpha LGM Calibration Forward Replay ===");

    // ═══════════════════════════════════════════════════════════════
    // Setup: flat yield curve, single swaption vol quote
    // ═══════════════════════════════════════════════════════════════

    Date asof(6, March, 2024);
    Settings::instance().evaluationDate() = asof;

    // Flat yield curve at 3%
    Handle<YieldTermStructure> yts(
        QuantLib::ext::make_shared<FlatForward>(asof, 0.03, Actual365Fixed()));

    // Swaption vol: 20% normal vol for 5Y into 5Y
    auto volQuote = QuantLib::ext::make_shared<SimpleQuote>(0.20);
    Handle<Quote> volHandle(volQuote);

    // Euribor 6M index
    auto euribor = QuantLib::ext::make_shared<Euribor6M>(yts);

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Baseline calibration (no AADC)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("--- Step 1: Baseline (no AADC) ---");

    double baseAlpha;
    {
        // 1-point piecewise constant alpha parametrization
        Array aTimes(0);  // no break times = 1 constant alpha
        Array aValues(1, 0.01);  // initial alpha = 0.01
        Array hTimes(0);
        Array hValues(1, 0.01);  // fixed reversion

        auto param = QuantLib::ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
            EURCurrency(), yts, aTimes, aValues, hTimes, hValues);

        auto lgm = QuantLib::ext::make_shared<LinearGaussMarkovModel>(param);

        // Swaption helper: 5Y expiry, 5Y term, ATM
        auto helper = QuantLib::ext::make_shared<SwaptionHelper>(
            5 * Years, 5 * Years, volHandle, euribor,
            1 * Years, Actual365Fixed(), Actual365Fixed(), yts,
            BlackCalibrationHelper::RelativePriceError);

        // Pricing engine for calibration
        auto engine = QuantLib::ext::make_shared<AnalyticLgmSwaptionEngine>(lgm, yts);
        helper->setPricingEngine(engine);

        BOOST_TEST_MESSAGE("  Helper market value: " << helper->marketValue());
        BOOST_TEST_MESSAGE("  Helper model value (pre-calib): " << helper->modelValue());

        // Calibrate
        LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
        EndCriteria ec(1000, 500, 1e-8, 1e-8, 1e-8);
        lgm->calibrateVolatilitiesIterative({helper}, lm, ec);

        auto alphas = param->parameterValues(0);
        baseAlpha = AAD_PASSIVE(alphas[0]);
        BOOST_TEST_MESSAGE("  Calibrated alpha = " << scientific << setprecision(15) << baseAlpha);
        BOOST_TEST_MESSAGE("  Calibration error: " << helper->calibrationError());
        BOOST_CHECK(baseAlpha != 0.01);  // must have changed from initial
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 2: AADC Recording — same calibration under recording
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: AADC Recording ---");

    auto aad_funcs = make_shared<aadc::AADCFunctions<__m256d>>();
    aad_funcs->setOption(aadc::AADC_UseCompressedCode, 0);
    aad_funcs->startRecording();
    AADCDebugStart();

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskIncrementalPricing;
    registry.aadc_kernel = aad_funcs;

    // Swaption vol as AADC input
    Real vol = volQuote->value();
    vol = aadcRegisterMarketInput(vol, "SWAPTION_VOL_5Y5Y", AADCInputQuote, 0.0);
    volQuote->setValue(vol);

    // Build LGM model and calibrate (inside recording)
    Array aTimes(0);
    Array aValues(1, Real(0.01));
    Array hTimes(0);
    Array hValues(1, Real(0.01));

    auto param = QuantLib::ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
        EURCurrency(), yts, aTimes, aValues, hTimes, hValues);

    auto lgm = QuantLib::ext::make_shared<LinearGaussMarkovModel>(param);

    auto helper = QuantLib::ext::make_shared<SwaptionHelper>(
        5 * Years, 5 * Years, volHandle, euribor,
        1 * Years, Actual365Fixed(), Actual365Fixed(), yts,
        BlackCalibrationHelper::RelativePriceError);

    auto engine = QuantLib::ext::make_shared<AnalyticLgmSwaptionEngine>(lgm, yts);
    helper->setPricingEngine(engine);

    // Force marketValue computation ON TAPE before calibration.
    // Without this, the paused pre-solve in AADCLevenbergMarquardtMinimize
    // triggers performCalculations() off-tape, caching marketValue_.
    // The subsequent on-tape recording reads the cached value (no vol dependency).
    Real mv = helper->marketValue();
    BOOST_TEST_MESSAGE("  marketValue (on tape) = " << AAD_PASSIVE_SAFE(mv));

    LevenbergMarquardt lm(1e-8, 1e-8, 1e-8);
    EndCriteria ec(1000, 500, 1e-8, 1e-8, 1e-8);
    lgm->calibrateVolatilitiesIterative({helper}, lm, ec);

    auto alphasRec = param->parameterValues(0);
    double recAlpha = AAD_PASSIVE_SAFE(alphasRec[0]);
    BOOST_TEST_MESSAGE("  Recording alpha = " << scientific << setprecision(15) << recAlpha);
    BOOST_CHECK_CLOSE(recAlpha, baseAlpha, 0.01);

    // Mark calibrated alpha as output (like LGMAlphaProbeEngine)
    Real output = alphasRec[0] * Real(1e8);
    auto output_res = output.markAsOutput();
    registry.outputs.push_back({"alpha_scaled", output_res});

    AADCDebugStop();
    aad_funcs->stopRecording();

    auto warnings = aad_funcs->getPassiveWarnings();
    BOOST_TEST_MESSAGE("  Active-to-passive conversions: " << warnings.size());
    for (const auto& w : warnings) {
        BOOST_TEST_MESSAGE("    " << w.location << ":" << w.line << " : " << w.col << " count: " << w.count);
    }

    BOOST_TEST_MESSAGE("  Block tree:");
    aadc::printBlocks(aad_funcs->getTopBlock());

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Forward Replay
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Forward Replay ---");

    auto ws = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr(aad_funcs, ws);
    kr.top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    kr.top_context.use_prev_solution = true;

    // Set input to recording value
    for (size_t i = 0; i < registry.inputs.size(); ++i) {
        ws->valp(registry.inputs[i].second)[0] = registry.input_values[i];
    }

    kr.forward();

    double replayOutput = ws->valp(output_res)[0];
    double replayAlpha = replayOutput / 1e8;

    BOOST_TEST_MESSAGE("  Forward replay alpha = " << scientific << setprecision(15) << replayAlpha);
    BOOST_TEST_MESSAGE("  Expected (baseline)  = " << scientific << setprecision(15) << baseAlpha);
    BOOST_TEST_MESSAGE("  Initial guess        = 0.01");

    // Check: what does the calibration error look like at the replay alpha?
    {
        Array av2(1, Real(replayAlpha));
        Array ht2(0); Array hv2(1, Real(0.01)); Array at2(0);
        auto p2 = QuantLib::ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
            EURCurrency(), yts, at2, av2, ht2, hv2);
        auto m2 = QuantLib::ext::make_shared<LinearGaussMarkovModel>(p2);
        auto h2 = QuantLib::ext::make_shared<SwaptionHelper>(
            5 * Years, 5 * Years, volHandle, euribor,
            1 * Years, Actual365Fixed(), Actual365Fixed(), yts,
            BlackCalibrationHelper::RelativePriceError);
        h2->setPricingEngine(QuantLib::ext::make_shared<AnalyticLgmSwaptionEngine>(m2, yts));
        BOOST_TEST_MESSAGE("  Cost at replay alpha: calibError=" << h2->calibrationError()
                           << " modelValue=" << h2->modelValue()
                           << " marketValue=" << h2->marketValue());
    }

    // Run forward AGAIN (this is what runReverse does internally)
    // to check if success flag persists
    for (size_t i = 0; i < registry.inputs.size(); ++i)
        ws->valp(registry.inputs[i].second)[0] = registry.input_values[i];
    kr.forward();
    double replayAlpha2 = ws->valp(output_res)[0] / 1e8;
    BOOST_TEST_MESSAGE("  Forward #2 alpha     = " << scientific << setprecision(15) << replayAlpha2);

    // Now reverse
    ws->resetDiff();
    ws->diffp(output_res)[0] = 1.0;
    kr.reverse();
    double adjoint_inline = 0.0;
    if (!registry.inputs.empty())
        adjoint_inline = ws->diffp(registry.inputs[0].second)[0];
    BOOST_TEST_MESSAGE("  Adjoint (inline fwd+rev) = " << adjoint_inline);

    // Also try without use_prev_solution to compare
    {
        auto ws2 = aad_funcs->createWorkSpace();
        aadc::KernelRunner kr2(aad_funcs, ws2);
        kr2.top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
        kr2.top_context.use_prev_solution = false;
        for (size_t i = 0; i < registry.inputs.size(); ++i)
            ws2->valp(registry.inputs[i].second)[0] = registry.input_values[i];
        kr2.forward();
        double alpha_noprev = ws2->valp(output_res)[0] / 1e8;
        BOOST_TEST_MESSAGE("  use_prev_solution=false alpha = " << scientific << setprecision(15) << alpha_noprev);
    }

    // THE BUG: if the LM optimizer block's convergence threshold (1e-5) rejects
    // the replay solution, alpha stays at 0.01 (initial value).
    BOOST_CHECK_CLOSE(replayAlpha, baseAlpha, 1.0);  // 1% tolerance

    // ═══════════════════════════════════════════════════════════════
    // Step 4: Reverse Pass + FD Validation (FRESH KernelRunner — single fwd+rev)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: Reverse Pass ---");

    // Use FRESH KernelRunner — single forward then reverse, no prior forward
    auto ws3 = aad_funcs->createWorkSpace();
    aadc::KernelRunner kr3(aad_funcs, ws3);
    kr3.top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    kr3.top_context.use_prev_solution = true;
    for (size_t i = 0; i < registry.inputs.size(); ++i)
        ws3->valp(registry.inputs[i].second)[0] = registry.input_values[i];
    kr3.forward();
    // Dump solver block states
    {
        auto& bs = kr3.block_states;
        BOOST_TEST_MESSAGE("  block_states size: " << bs.size());
        for (size_t bi = 0; bi < bs.size(); ++bi) {
            if (!bs[bi]) continue;
            // Try QL optimizer (LM)
            auto lm = dynamic_pointer_cast<QLOptimizerBlockRunnerData>(bs[bi]);
            if (lm) {
                BOOST_TEST_MESSAGE("  [" << bi << "] QLOptimizer: success[0]=" << lm->success[0]
                    << " error[0]=" << lm->error[0]
                    << " num_try[0]=" << lm->num_try[0]
                    << " jacobian[0]=" << (lm->jacobian.empty() ? 0 : lm->jacobian[0].rows()) << "x"
                    << (lm->jacobian.empty() ? 0 : lm->jacobian[0].cols()));
                if (!lm->solution.empty() && !lm->solution[0].empty())
                    BOOST_TEST_MESSAGE("    solution[0][0]=" << lm->solution[0][0]);
                if (!lm->jacobian.empty() && lm->jacobian[0].size() > 0)
                    BOOST_TEST_MESSAGE("    jacobian[0](0,0)=" << lm->jacobian[0](0,0));
                if (!lm->solution_diff_before.empty())
                    BOOST_TEST_MESSAGE("    before_dx size=" << lm->solution_diff_before.size());
                if (!lm->solution_diff_after.empty())
                    BOOST_TEST_MESSAGE("    after_dx size=" << lm->solution_diff_after.size());
                continue;
            }
            // Try QL 1D solver (Brent)
            auto s1d = dynamic_pointer_cast<QuantLib::QLSolverBlockRunnerData>(bs[bi]);
            if (s1d) {
                BOOST_TEST_MESSAGE("  [" << bi << "] QL1DSolver: success[0]=" << s1d->success[0]
                    << " root[0]=" << s1d->root[0]
                    << " dy_dx[0]=" << s1d->dy_dx[0]);
                continue;
            }
            BOOST_TEST_MESSAGE("  [" << bi << "] Unknown type");
        }
    }
    ws3->resetDiff();
    ws3->diffp(output_res)[0] = 1.0;
    kr3.reverse();

    // Dump LM state and vol adjoint AFTER reverse
    {
        auto lm = dynamic_pointer_cast<QLOptimizerBlockRunnerData>(kr3.block_states[0]);
        if (lm) {
            BOOST_TEST_MESSAGE("  [AFTER REV] success[0]=" << lm->success[0]);
            if (!lm->solution_diff_before.empty() && !lm->solution_diff_before[0].empty())
                BOOST_TEST_MESSAGE("  [AFTER REV] before_dx[0]=" << lm->solution_diff_before[0][0]);
            if (!lm->solution_diff_after.empty() && !lm->solution_diff_after[0].empty())
                BOOST_TEST_MESSAGE("  [AFTER REV] after_dx[0]=" << lm->solution_diff_after[0][0]);
        }
        // Check ALL input adjoints
        for (size_t i = 0; i < registry.inputs.size(); ++i) {
            double adj = ws3->diffp(registry.inputs[i].second)[0];
            BOOST_TEST_MESSAGE("  [AFTER REV] input[" << i << "] " << registry.inputs[i].first
                               << " adjoint=" << adj);
        }
        // Also check output adjoint (should still be 1.0 seed)
        BOOST_TEST_MESSAGE("  [AFTER REV] output adjoint=" << ws3->diffp(output_res)[0]);
    }

    if (!registry.inputs.empty()) {
        double adjoint = ws3->diffp(registry.inputs[0].second)[0];
        BOOST_TEST_MESSAGE("  d(alpha*1e8)/d(vol) [fresh kr] = " << adjoint);

        // FD validation
        double h = 1e-6;
        double alphaUp, alphaDn;
        for (int sign : {+1, -1}) {
            auto vq = QuantLib::ext::make_shared<SimpleQuote>(0.20 + sign * h);
            Handle<Quote> vh(vq);
            auto idx = QuantLib::ext::make_shared<Euribor6M>(yts);

            Array at(0), av(1, Real(0.01)), ht(0), hv(1, Real(0.01));
            auto p = QuantLib::ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
                EURCurrency(), yts, at, av, ht, hv);
            auto m = QuantLib::ext::make_shared<LinearGaussMarkovModel>(p);
            auto hlp = QuantLib::ext::make_shared<SwaptionHelper>(
                5 * Years, 5 * Years, vh, idx,
                1 * Years, Actual365Fixed(), Actual365Fixed(), yts,
                BlackCalibrationHelper::RelativePriceError);
            hlp->setPricingEngine(QuantLib::ext::make_shared<AnalyticLgmSwaptionEngine>(m, yts));
            LevenbergMarquardt lmFd(1e-8, 1e-8, 1e-8);
            EndCriteria ecFd(1000, 500, 1e-8, 1e-8, 1e-8);
            m->calibrateVolatilitiesIterative({hlp}, lmFd, ecFd);
            double a = AAD_PASSIVE(p->parameterValues(0)[0]);
            if (sign > 0) alphaUp = a; else alphaDn = a;
        }
        double fdDeriv = (alphaUp - alphaDn) / (2 * h) * 1e8;
        BOOST_TEST_MESSAGE("  FD d(alpha*1e8)/d(vol) = " << fdDeriv);

        if (abs(fdDeriv) > 1e-6) {
            double relErr = abs(adjoint - fdDeriv) / abs(fdDeriv);
            BOOST_TEST_MESSAGE("  relErr = " << relErr);
            BOOST_CHECK_SMALL(relErr, 0.05);
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()
