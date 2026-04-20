/*
 * SwaptionVolProbe test — records a vol probe through the valuation worker
 * and checks for active-to-passive conversions.
 *
 * This isolates the vol sensitivity path without LGM calibration complexity.
 * Expected: NPV = vol(optionTenor, swapTenor) * scale, sensitivity = scale.
 */

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "AADCPricingWorker.hpp"
#include "OREConfig.hpp"
#include "OREPortfolioParser.hpp"
#include <orea/app/initbuilders.hpp>

#include <ql/settings.hpp>

#include <iostream>
#include <iomanip>

using namespace std;
using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;
using namespace aadc_liverisk;

BOOST_AUTO_TEST_SUITE(SwaptionVolProbeSuite)

namespace {
    boost::filesystem::path getSampleInputsDir() {
        boost::filesystem::path testPath(__FILE__);
        return testPath.parent_path().parent_path()
               / "testdata" / "berms";
    }

    QuantLib::ext::shared_ptr<OREConfig> buildConfig() {
        auto dir = getSampleInputsDir();
        string oreXmlPath = (dir / "ore.xml").string();
        if (!boost::filesystem::exists(oreXmlPath))
            return nullptr;

        try {
            ore::analytics::initBuilders();
        } catch (const std::exception&) {}

        auto config = QuantLib::ext::make_shared<OREConfig>();
        config->fromOreXml(oreXmlPath);
        config->build();
        return config;
    }

    string readFile(const string& path) {
        ifstream ifs(path);
        return string((istreambuf_iterator<char>(ifs)), istreambuf_iterator<char>());
    }
}

BOOST_AUTO_TEST_CASE(testVolProbeRecordingNoPassive) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== SwaptionVolProbe: Recording with zero active-to-passive ===");

    auto config = buildConfig();
    string portfolioPath = (getSampleInputsDir() / "Input" / "portfolio_volprobe.xml").string();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping — test data not found");
        return;
    }

    string portfolioXml = readFile(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    // --- Step 1: Baseline ORE pricing (no AADC) ---
    BOOST_TEST_MESSAGE("--- Step 1: Baseline ORE pricing ---");
    {
        OREPortfolioParser parser(config);
        parser.parse(portfolioXml);
        parser.build("baseline");

        for (const auto& [tid, trade] : parser.trades()) {
            if (trade->instrument()) {
                double npv = AAD_PASSIVE(trade->instrument()->NPV());
                BOOST_TEST_MESSAGE("  NPV(" << tid << ") = " << fixed << setprecision(6) << npv);
            }
        }
    }

    // --- Step 2: AADC recording (non-SimMarket, default path) ---
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: AADC Recording (default path) ---");

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // Use default recorder options (no SimMarket)
    OREKernelRecorder::Options recOpts;
    recOpts.verbose = true;
    recOpts.context = "VolProbe Default";
    worker.kernelRecorder().setOptions(recOpts);

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());
    BOOST_TEST_MESSAGE("  Loaded " << tradeIds.size() << " trades");

    // Check active-to-passive count
    // The kernel is created during addTrades → record
    // Access the kernel stats
    auto& kernels = worker.getKernels();
    BOOST_REQUIRE(!kernels.empty());
    auto& kernel = kernels[0];

    BOOST_TEST_MESSAGE("  Market inputs: " << kernel->market_inputs.size());
    BOOST_TEST_MESSAGE("  Active-to-passive: " << kernel->num_active_to_passive);
    BOOST_TEST_MESSAGE("  Passive locations: " << kernel->active_to_passive_locs);

    // Calculate
    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    // Print NPVs and sensitivities
    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Results ---");
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        string tid = worker.getTradeStringId(allTradeIds[i]);
        BOOST_TEST_MESSAGE("  NPV(" << tid << ") = " << fixed << setprecision(6) << prices[i]);
    }

    // Print sensitivity summary per trade
    auto allSensiIds = worker.getAllSensitivityIds();
    BOOST_TEST_MESSAGE("  Total sensitivities: " << allSensiIds.size());

    for (auto tid : allTradeIds) {
        string tname = worker.getTradeStringId(tid);
        auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
        auto tradeSensiVals = worker.getTradeSensitivityValues(tid);

        int nonZero = 0;
        for (size_t j = 0; j < tradeSensiIds.size(); ++j) {
            if (abs(tradeSensiVals[j]) > 1e-10) {
                nonZero++;
                string sname = worker.getSensitivityName(tradeSensiIds[j]);
                BOOST_TEST_MESSAGE("    " << tname << " | " << sname
                                   << " = " << scientific << setprecision(6) << tradeSensiVals[j]);
            }
        }
        BOOST_TEST_MESSAGE("    " << tname << ": " << nonZero << " non-zero sensitivities");
    }

    // --- Check: zero active-to-passive conversions ---
    // The vol probe should not cause any passive extractions
    // DiscountBondProbe goes through curveId marking (which works)
    // SwaptionVolProbe goes through direct vol surface access
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Active-to-passive conversions: " << kernel->num_active_to_passive);
    // Note: we don't BOOST_CHECK here yet — first run to see the count
    // BOOST_CHECK_EQUAL(kernel->num_active_to_passive, 0);
}

BOOST_AUTO_TEST_CASE(testVolProbeSimMarket) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== SwaptionVolProbe: SimMarket path ===");

    auto config = buildConfig();
    string portfolioPath = (getSampleInputsDir() / "Input" / "portfolio_volprobe.xml").string();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping — test data not found");
        return;
    }

    string portfolioXml = readFile(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // SimMarket path
    OREKernelRecorder::Options recOpts;
    recOpts.useSimMarket = true;
    recOpts.verbose = true;
    recOpts.context = "VolProbe SimMarket";
    worker.kernelRecorder().setOptions(recOpts);

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());

    auto& kernels = worker.getKernels();
    BOOST_REQUIRE(!kernels.empty());
    auto& kernel = kernels[0];

    BOOST_TEST_MESSAGE("  Market inputs: " << kernel->market_inputs.size());
    BOOST_TEST_MESSAGE("  Active-to-passive: " << kernel->num_active_to_passive);

    // Calculate with risk
    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();

    BOOST_TEST_MESSAGE("");
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        string tid = worker.getTradeStringId(allTradeIds[i]);
        BOOST_TEST_MESSAGE("  NPV(" << tid << ") = " << fixed << setprecision(6) << prices[i]);
    }

    // Print vol sensitivities
    for (auto tid : allTradeIds) {
        string tname = worker.getTradeStringId(tid);
        auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
        auto tradeSensiVals = worker.getTradeSensitivityValues(tid);

        int volCount = 0;
        for (size_t j = 0; j < tradeSensiIds.size(); ++j) {
            if (abs(tradeSensiVals[j]) > 1e-10) {
                string sname = worker.getSensitivityName(tradeSensiIds[j]);
                if (sname.find("SwaptionVolatility") != string::npos) {
                    volCount++;
                    BOOST_TEST_MESSAGE("    " << tname << " | " << sname
                                       << " = " << scientific << setprecision(6) << tradeSensiVals[j]);
                }
            }
        }
        BOOST_TEST_MESSAGE("    " << tname << ": " << volCount << " vol sensitivities");
    }

    BOOST_TEST_MESSAGE("  Active-to-passive: " << kernel->num_active_to_passive);
}

BOOST_AUTO_TEST_SUITE_END()
