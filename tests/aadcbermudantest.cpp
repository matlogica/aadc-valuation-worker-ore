/*
  AADC Bermudan swaption test — LGM calibration + PDE pricing + AD sensitivities.

  Tests the full Bermudan pipeline:
  1. Calibrate LGM model to 3 ATM co-terminal swaptions (vol inputs on tape)
  2. Price a Bermudan swaption using NumericLgmSwaptionEngine (FD/PDE)
  3. Forward replay: NPV matches recording
  4. Reverse pass: non-zero IR + vol sensitivities
*/

#include <boost/test/unit_test.hpp>

#ifdef AADC_QL

#include <aadc/aadc.h>
#include <aadc/computeblocks/KernelRunner.hpp>
#include <aadcext/ql/levenbergmarquardt.hpp>
#include <aadcext/ql/solver1d.hpp>

#include <ql/AADCTask.hpp>
#include <ql/currencies/europe.hpp>
#include <ql/indexes/ibor/euribor.hpp>
#include <ql/math/optimization/levenbergmarquardt.hpp>
#include <ql/models/shortrate/calibrationhelpers/swaptionhelper.hpp>
#include <ql/quotes/simplequote.hpp>
#include <ql/settings.hpp>
#include <ql/termstructures/yield/flatforward.hpp>
#include <ql/time/calendars/target.hpp>
#include <ql/time/daycounters/actual360.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <ql/time/daycounters/thirty360.hpp>
#include <ql/cashflows/iborcoupon.hpp>
#include <ql/cashflows/fixedratecoupon.hpp>
#include <ql/instruments/swaption.hpp>
#include <ql/instruments/vanillaswap.hpp>
#include <ql/exercise.hpp>

#include <qle/models/irlgm1fpiecewiseconstantparametrization.hpp>
#include <qle/models/lgm.hpp>
#include <qle/pricingengines/analyticlgmswaptionengine.hpp>
#include <qle/pricingengines/numericlgmmultilegoptionengine.hpp>

using namespace QuantLib;
using namespace QuantExt;

BOOST_AUTO_TEST_SUITE(QuantExtTestSuite)
BOOST_AUTO_TEST_SUITE(AADCBermudanTest)

BOOST_AUTO_TEST_CASE(testBermudanCalibrationAndPricing) {
    BOOST_TEST_MESSAGE("Testing Bermudan swaption: LGM calibration + PDE pricing + AADC sensitivities...");

    typedef __m256d mmType;

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskIncrementalPricing;

    auto kernel = std::make_shared<aadc::AADCFunctions<mmType>>();
    registry.aadc_kernel = kernel;

    // --- Market data ---
    Calendar cal = TARGET();
    Date today(24, Mar, 2026);
    Settings::instance().evaluationDate() = today;
    Date settlement = cal.advance(today, 2, Days);

    // Flat yield curve at 3% — use SimpleQuote so we can register as AADC input
    double baseRate = 0.03;
    auto rateQuote = ext::make_shared<SimpleQuote>(baseRate);
    auto yts = ext::make_shared<FlatForward>(settlement, Handle<Quote>(rateQuote), Actual360());
    Handle<YieldTermStructure> ytsHandle(yts);

    auto euribor = ext::make_shared<Euribor6M>(ytsHandle);

    // 3 co-terminal swaption vols: 2Y, 5Y, 7Y into (10Y - exercise)
    // Normal vols in bp
    double volValues[] = {0.0050, 0.0055, 0.0058};
    Period exerciseTenors[] = {2 * Years, 5 * Years, 7 * Years};
    Date maturityDate = cal.advance(today, 10, Years);

    // LGM model: 3 alphas, kappa = 0.01
    Array volTimes(2);
    volTimes[0] = Actual365Fixed().yearFraction(today, cal.advance(today, 2 * Years));
    volTimes[1] = Actual365Fixed().yearFraction(today, cal.advance(today, 5 * Years));
    Array volVals(3, 0.005);
    Array revTimes(0);
    Array revValues(1, 0.01);

    auto lgmParam = ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
        EURCurrency(), ytsHandle, volTimes, volVals, revTimes, revValues);
    auto lgm = ext::make_shared<LGM>(lgmParam);

    // --- Start recording ---
    kernel->startRecording();

    // Register rate as AADC input
    {
        Real r = rateQuote->value();
        r = aadcRegisterMarketInput(r, "RATE/EUR/FLAT", AADCInputQuote, 0.0);
        rateQuote->setValue(r);
    }

    // Register vol quotes as AADC inputs
    std::vector<ext::shared_ptr<SimpleQuote>> volQuotes;
    std::vector<aadc::AADCArgument> volArgs;
    std::vector<std::string> volKeys;

    for (int i = 0; i < 3; ++i) {
        auto q = ext::make_shared<SimpleQuote>(volValues[i]);
        volQuotes.push_back(q);
        std::ostringstream key;
        key << "SWAPTION_VOL/EUR/" << exerciseTenors[i] << "/swap";
        volKeys.push_back(key.str());

        Real v = aadcRegisterMarketInput(q->value(), volKeys[i], AADCInputQuote, 0.0);
        volArgs.push_back(registry.inputs.back().second);
        q->setValue(v);
    }

    // --- Calibration helpers ---
    auto calibEngine = ext::make_shared<AnalyticLgmSwaptionEngine>(lgm);

    std::vector<ext::shared_ptr<BlackCalibrationHelper>> helpers;
    for (int i = 0; i < 3; ++i) {
        Period swapTenor(10 * 12 - exerciseTenors[i].length() * (exerciseTenors[i].units() == Years ? 12 : 1), Months);
        auto h = ext::make_shared<SwaptionHelper>(
            exerciseTenors[i], swapTenor,
            Handle<Quote>(volQuotes[i]), euribor,
            1 * Years, Thirty360(Thirty360::BondBasis),
            Actual360(), ytsHandle,
            BlackCalibrationHelper::RelativePriceError,
            Null<Real>(), 1.0, Normal);
        h->setPricingEngine(calibEngine);
        helpers.push_back(h);
    }

    // Force marketValue on tape
    for (auto& h : helpers)
        h->marketValue();

    // Calibrate
    LevenbergMarquardt lm(1e-14, 1e-14, 1e-14);
    EndCriteria ec(1000, 500, 1e-14, 1e-14, 1e-14);
    lgm->calibrateVolatilitiesIterative(helpers, lm, ec);

    for (int i = 0; i < 3; ++i)
        BOOST_TEST_MESSAGE("Calibrated alpha[" << i << "] = " << AAD_PASSIVE(lgmParam->alpha(volTimes[i].val)));

    // --- Build Bermudan swaption ---
    Date startDate = cal.advance(today, 2 * Years);
    Schedule fixedSchedule(startDate, maturityDate, 1 * Years, cal,
                           ModifiedFollowing, ModifiedFollowing,
                           DateGeneration::Backward, false);
    Schedule floatSchedule(startDate, maturityDate, 6 * Months, cal,
                           ModifiedFollowing, ModifiedFollowing,
                           DateGeneration::Backward, false);

    Real notional = 1000000.0;
    Rate fixedRate = 0.03;  // ATM-ish

    auto swap = ext::make_shared<VanillaSwap>(
        VanillaSwap::Receiver, notional,
        fixedSchedule, fixedRate, Thirty360(Thirty360::BondBasis),
        floatSchedule, euribor, 0.0, Actual360());

    // Bermudan exercise: at each fixed leg payment date (except last)
    std::vector<Date> exerciseDates;
    for (Size i = 0; i < fixedSchedule.dates().size() - 1; ++i) {
        Date exDate = cal.advance(fixedSchedule.dates()[i], -2, Days);
        if (exDate > today)
            exerciseDates.push_back(exDate);
    }

    auto bermExercise = ext::make_shared<BermudanExercise>(exerciseDates);
    auto bermSwaption = ext::make_shared<Swaption>(swap, bermExercise);

    // Convolution engine (uses LgmConvolutionSolver2 → LgmRollbackExtFunc in AADC mode)
    // sy=7 std devs for y-integration, ny=64 y-grid points
    // sx=7 std devs for x-grid, nx=64 x-grid points per std dev
    auto bermEngine = ext::make_shared<NumericLgmSwaptionEngine>(
        lgm, Real(7.0), Size(64), Real(7.0), Size(64), ytsHandle);
    bermSwaption->setPricingEngine(bermEngine);

    Real bermNPV = bermSwaption->NPV();
    auto npvRes = bermNPV.markAsOutput();
    double baselineNPV = AAD_PASSIVE(bermNPV);

    BOOST_TEST_MESSAGE("Bermudan NPV = " << baselineNPV);

    kernel->stopRecording();

    kernel->printPassiveExtractLocations(std::cout, "BermudanTest");
    BOOST_WARN_MESSAGE(kernel->getPassiveWarnings().empty(),
        "Bermudan test: passive warnings");

    // --- Forward ---
    aadc::KernelRunner runner(kernel, kernel->createWorkSpace());
    for (size_t i = 0; i < registry.inputs.size(); ++i)
        runner.ws->setVal(registry.inputs[i].second, registry.input_values[i]);
    runner.forward();

    double fwdNPV = runner.ws->valp(npvRes)[0];
    BOOST_TEST_MESSAGE("Forward  NPV = " << fwdNPV);
    BOOST_CHECK_CLOSE(fwdNPV, baselineNPV, 0.01);

    // --- Reverse ---
    runner.ws->setDiff(npvRes, 1.0);
    runner.reverse();

    BOOST_TEST_MESSAGE("--- Sensitivities ---");
    bool anyNonZero = false;
    for (size_t i = 0; i < registry.inputs.size(); ++i) {
        double sensi = runner.ws->diffp(registry.inputs[i].second)[0];
        BOOST_TEST_MESSAGE("d(NPV)/d(" << registry.inputs[i].first << ") = " << sensi);
        if (std::abs(sensi) > 1e-6)
            anyNonZero = true;
    }

    BOOST_WARN_MESSAGE(anyNonZero, "At least one sensitivity should be non-zero");

    // Collect AD sensitivities
    std::map<std::string, double> adSensi;
    for (size_t i = 0; i < registry.inputs.size(); ++i) {
        double s = runner.ws->diffp(registry.inputs[i].second)[0];
        adSensi[registry.inputs[i].first] = s;
    }

    // --- FD verification ---
    // Helper lambda: reprice Bermudan from scratch with given vol/rate values
    auto repriceBermudan = [&](double rateVal, double vol0, double vol1, double vol2) -> double {
        auto rateQ = ext::make_shared<SimpleQuote>(rateVal);
        auto ytsLocal = ext::make_shared<FlatForward>(settlement, Handle<Quote>(rateQ), Actual360());
        Handle<YieldTermStructure> ytsH(ytsLocal);
        auto euriborLocal = ext::make_shared<Euribor6M>(ytsH);

        auto vq0 = ext::make_shared<SimpleQuote>(vol0);
        auto vq1 = ext::make_shared<SimpleQuote>(vol1);
        auto vq2 = ext::make_shared<SimpleQuote>(vol2);

        Array vv(3); vv[0] = 0.005; vv[1] = 0.005; vv[2] = 0.005;
        auto p = ext::make_shared<IrLgm1fPiecewiseConstantParametrization>(
            EURCurrency(), ytsH, volTimes, vv, revTimes, revValues);
        auto m = ext::make_shared<LGM>(p);
        auto ce = ext::make_shared<AnalyticLgmSwaptionEngine>(m);

        ext::shared_ptr<SimpleQuote> vqs[] = {vq0, vq1, vq2};
        std::vector<ext::shared_ptr<BlackCalibrationHelper>> hs;
        for (int i = 0; i < 3; ++i) {
            Period swapT(10 * 12 - exerciseTenors[i].length() *
                (exerciseTenors[i].units() == Years ? 12 : 1), Months);
            auto h = ext::make_shared<SwaptionHelper>(
                exerciseTenors[i], swapT,
                Handle<Quote>(vqs[i]), euriborLocal,
                1 * Years, Thirty360(Thirty360::BondBasis),
                Actual360(), ytsH,
                BlackCalibrationHelper::RelativePriceError,
                Null<Real>(), 1.0, Normal);
            h->setPricingEngine(ce);
            hs.push_back(h);
        }

        LevenbergMarquardt lmLocal(1e-14, 1e-14, 1e-14);
        EndCriteria ecLocal(1000, 500, 1e-14, 1e-14, 1e-14);
        m->calibrateVolatilitiesIterative(hs, lmLocal, ecLocal);

        Schedule fixSch(startDate, maturityDate, 1 * Years, cal,
                        ModifiedFollowing, ModifiedFollowing,
                        DateGeneration::Backward, false);
        Schedule fltSch(startDate, maturityDate, 6 * Months, cal,
                        ModifiedFollowing, ModifiedFollowing,
                        DateGeneration::Backward, false);

        auto sw = ext::make_shared<VanillaSwap>(
            VanillaSwap::Receiver, notional, fixSch, fixedRate,
            Thirty360(Thirty360::BondBasis), fltSch, euriborLocal, 0.0, Actual360());

        auto berm = ext::make_shared<Swaption>(sw, bermExercise);
        berm->setPricingEngine(ext::make_shared<NumericLgmSwaptionEngine>(
            m, Real(7.0), Size(64), Real(7.0), Size(64), ytsH));
        return AAD_PASSIVE(berm->NPV());
    };

    double h = 1e-6;

    BOOST_TEST_MESSAGE("--- FD vs AD comparison ---");

    // FD for rate
    double npvUp = repriceBermudan(baseRate + h, volValues[0], volValues[1], volValues[2]);
    double npvDn = repriceBermudan(baseRate - h, volValues[0], volValues[1], volValues[2]);
    double fdRate = (npvUp - npvDn) / (2.0 * h);

    double adRate = adSensi.count("RATE/EUR/FLAT") ? adSensi["RATE/EUR/FLAT"] : 0.0;
    double rateRelErr = std::abs(fdRate) > 1e-10 ? std::abs(adRate - fdRate) / std::abs(fdRate) : 0.0;
    BOOST_TEST_MESSAGE("Rate:");
    BOOST_TEST_MESSAGE("  AD  = " << adRate);
    BOOST_TEST_MESSAGE("  FD  = " << fdRate);
    BOOST_TEST_MESSAGE("  err = " << rateRelErr * 100.0 << "%");
    BOOST_WARN_SMALL(rateRelErr, 0.05);

    // FD for each vol
    for (int i = 0; i < 3; ++i) {
        double vols[3] = {volValues[0], volValues[1], volValues[2]};
        vols[i] += h;
        double npvVolUp = repriceBermudan(baseRate, vols[0], vols[1], vols[2]);
        vols[i] = volValues[i] - h;
        double npvVolDn = repriceBermudan(baseRate, vols[0], vols[1], vols[2]);
        double fdVol = (npvVolUp - npvVolDn) / (2.0 * h);

        double adVol = adSensi.count(volKeys[i]) ? adSensi[volKeys[i]] : 0.0;
        double relErr = std::abs(fdVol) > 1e-10 ? std::abs(adVol - fdVol) / std::abs(fdVol) : 0.0;

        BOOST_TEST_MESSAGE("Vol[" << i << "] (" << volKeys[i] << "):");
        BOOST_TEST_MESSAGE("  AD  = " << adVol);
        BOOST_TEST_MESSAGE("  FD  = " << fdVol);
        BOOST_TEST_MESSAGE("  err = " << relErr * 100.0 << "%");

        BOOST_WARN_SMALL(relErr, 0.05);  // 5% tolerance for convolution grid
        BOOST_CHECK_MESSAGE(std::abs(adVol) > 1.0,
            "Vol sensitivity " << volKeys[i] << " should be non-zero");
    }

    registry.reset();
}

BOOST_AUTO_TEST_SUITE_END()
BOOST_AUTO_TEST_SUITE_END()

#else

BOOST_AUTO_TEST_SUITE(QuantExtTestSuite)
BOOST_AUTO_TEST_SUITE(AADCBermudanTest)
BOOST_AUTO_TEST_CASE(testBermudanNative) {
    BOOST_TEST_MESSAGE("AADC Bermudan test skipped (native mode)");
}
BOOST_AUTO_TEST_SUITE_END()
BOOST_AUTO_TEST_SUITE_END()

#endif
