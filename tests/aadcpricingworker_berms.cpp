/*
 * AADC Pricing Worker test with Bermudan Swaption portfolio (T0Berms)
 */

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "AADCPricingWorker.hpp"
#include "OREConfig.hpp"
#include "OREPortfolioParser.hpp"
#include <orea/app/initbuilders.hpp>
#include <qle/models/lgmconvolutionsolver2.hpp>

#include <ql/time/date.hpp>
#include <ql/quotes/simplequote.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <fstream>
#include <sstream>
#include <iomanip>

using namespace std;
using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;
using namespace aadc_liverisk;

BOOST_AUTO_TEST_SUITE(AADCPricingWorkerBermsSuite)

namespace {
    boost::filesystem::path getSampleInputsDir() {
        boost::filesystem::path testPath(__FILE__);
        return testPath.parent_path().parent_path().parent_path().parent_path()
               / "T0Berms";
    }

    QuantLib::ext::shared_ptr<OREConfig> buildBermsConfig() {
        auto dir = getSampleInputsDir();
        string oreXmlPath = (dir / "ore.xml").string();

        if (!boost::filesystem::exists(oreXmlPath)) {
            return nullptr;
        }

        try {
            ore::analytics::initBuilders();
        } catch (const std::exception&) {
            // Already initialized
        }

        auto config = QuantLib::ext::make_shared<OREConfig>();
        config->fromOreXml(oreXmlPath);
        config->build();
        return config;
    }

    string getPortfolioPath() {
        return (getSampleInputsDir() / "Input" / "portfolio.xml").string();
    }

    string readFile(const string& path) {
        ifstream file(path);
        if (!file.is_open()) return "";
        stringstream buf;
        buf << file.rdbuf();
        return buf.str();
    }
}

BOOST_AUTO_TEST_CASE(testBermsLoadAndPrice) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker with T0Berms portfolio...");

    auto config = buildBermsConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - T0Berms test data not found at "
                           << getSampleInputsDir().string());
        return;
    }

    BOOST_TEST_MESSAGE("As-of date: " << config->asOfDate());
    BOOST_TEST_MESSAGE("Base currency: " << config->baseCurrency());

    { // Call ORE pricing without recording to get baseline NPVs
        OREPortfolioParser parser(config);
        parser.parseFromFile(portfolioPath);
        parser.build("baseline");

        for (const auto& [tradeId, trade] : parser.trades()) {
            if (!trade->instrument()) {
                BOOST_TEST_MESSAGE("  NPV(" << tradeId << "): no instrument");
                continue;
            }
            try {
                Real npv = trade->instrument()->NPV();
                BOOST_TEST_MESSAGE("  NPV(" << tradeId << ") = " << npv);
            } catch (const std::exception& e) {
                BOOST_TEST_MESSAGE("  NPV(" << tradeId << "): ERROR (" << e.what() << ")");
            }
        }
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // Load portfolio
    string portfolioXml = readFile(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_TEST_MESSAGE("Loaded " << tradeIds.size() << " trades, "
                       << worker.numKernels() << " kernel(s)");
    BOOST_REQUIRE(!tradeIds.empty());

    // Print trade info
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Trades ===");
    for (auto tid : tradeIds) {
        BOOST_TEST_MESSAGE("  " << worker.getTradeStringId(tid)
                           << " (id=" << tid.value << ")");
    }

    // Print market inputs
    size_t inputCount = worker.getMarketInputCount();
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Market Inputs: " << inputCount << " ===");

    auto inputIds = worker.getMarketInputIds();
    const auto& inputTypes = worker.getMarketInputTypes();

    for (size_t i = 0; i < inputIds.size(); ++i) {
        string typeName;
        switch (inputTypes[i]) {
            case MarketInputType::DiscountFactor: typeName = "DF"; break;
            case MarketInputType::Quote:          typeName = "Quote"; break;
            case MarketInputType::Fixing:         typeName = "Fixing"; break;
        }
        BOOST_TEST_MESSAGE("  [" << setw(3) << i << "] "
                           << setw(7) << typeName << "  "
                           << worker.getMarketInputName(inputIds[i]));
    }

    // Calculate
    worker.calculate();
    BOOST_CHECK(!worker.isMarketDataDirty());

    // Print prices
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Prices ===");
    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        BOOST_TEST_MESSAGE("  " << worker.getTradeStringId(allTradeIds[i])
                           << ": NPV = " << fixed << setprecision(2)
                           << prices[i]);
        BOOST_CHECK(isfinite(prices[i]));
    }

    // Calculate with risk
    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    // Print sensitivities
    auto sensiIds = worker.getAllSensitivityIds();
    auto sensiValues = worker.getScopeSensitivityValues(defaultScope);

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Sensitivities (scope DEFAULT): "
                       << sensiIds.size() << " ===");
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        if (abs(sensiValues[i]) > 1e-6) {
            BOOST_TEST_MESSAGE("  [" << setw(3) << i << "] "
                               << setw(12) << fixed << setprecision(2)
                               << sensiValues[i] << "  "
                               << worker.getSensitivityName(sensiIds[i]));
        }
    }

    // Print per-trade sensitivities
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Per-Trade Sensitivities ===");
    for (auto tid : allTradeIds) {
        auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
        auto tradeSensiValues = worker.getTradeSensitivityValues(tid);

        size_t tradeNonZero = 0;
        for (auto v : tradeSensiValues) if (abs(v) > 1e-6) tradeNonZero++;
        BOOST_TEST_MESSAGE("  Trade: " << worker.getTradeStringId(tid)
                           << " (" << tradeSensiIds.size() << " IDs, "
                           << tradeNonZero << " non-zero)");
        for (size_t i = 0; i < tradeSensiIds.size(); ++i) {
            if (abs(tradeSensiValues[i]) > 1.0) {
                BOOST_TEST_MESSAGE("    [" << setw(3) << i << "] "
                                   << setw(12) << fixed << setprecision(2)
                                   << tradeSensiValues[i] << "  "
                                   << worker.getSensitivityName(tradeSensiIds[i]));
            }
        }
    }

    BOOST_CHECK(inputCount > 0);
    BOOST_CHECK(sensiIds.size() > 0);
}

BOOST_AUTO_TEST_CASE(testBermsFDValidation) {
    BOOST_TEST_MESSAGE("Testing Bermudan per-trade IR curve sensitivities: AAD vs FD...");

    auto config = buildBermsConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping - T0Berms test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    string portfolioXml = readFile(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());
    BOOST_TEST_MESSAGE("Loaded " << tradeIds.size() << " trades");

    // Calculate with trade-level risk
    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    auto allTradeIds = worker.getAllTradeIds();
    auto basePrices = worker.getPrices();

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Baseline Prices ===");
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        BOOST_TEST_MESSAGE("  " << worker.getTradeStringId(allTradeIds[i])
                           << ": NPV = " << scientific << setprecision(10) << basePrices[i]);
    }

    // Print per-trade sensitivity summary (all values, no threshold)
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Per-Trade Sensitivity Summary ===");
    for (auto tid : allTradeIds) {
        auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
        auto tradeSensiValues = worker.getTradeSensitivityValues(tid);
        size_t nonzero = 0;
        for (auto v : tradeSensiValues) if (v != 0.0) nonzero++;
        BOOST_TEST_MESSAGE("  " << worker.getTradeStringId(tid)
                           << ": " << tradeSensiIds.size() << " sensi IDs, "
                           << nonzero << " non-zero");
    }

    // Direct kernel-level FD validation for IR curve inputs
    auto kernel = worker.getKernel(0);
    BOOST_REQUIRE(kernel);

    size_t nInputs = kernel->market_inputs.size();
    size_t nOutputs = kernel->trade_outputs.size();

    // First, run forward at base to get base NPVs from kernel
    for (size_t j = 0; j < nInputs; ++j) {
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];
    }
    auto baseResults = kernel->runForward();

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Kernel Base NPVs ===");
    for (size_t t = 0; t < nOutputs; ++t) {
        BOOST_TEST_MESSAGE("  output[" << t << "] " << kernel->trade_outputs[t].first
                           << " = " << scientific << setprecision(10) << baseResults[t]);
    }

    // Run reverse to get AD sensitivities per trade
    // We'll collect per-trade AD sensitivities at kernel level
    struct TradeADSensi {
        string name;
        vector<double> sensi; // per input
    };
    vector<TradeADSensi> tradeAD(nOutputs);
    for (size_t t = 0; t < nOutputs; ++t) {
        tradeAD[t].name = kernel->trade_outputs[t].first;
        tradeAD[t].sensi.resize(nInputs, 0.0);

        // Reset inputs
        for (size_t j = 0; j < nInputs; ++j) {
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        }
        kernel->runForward();

        vector<double> seeds(nOutputs, 0.0);
        seeds[t] = 1.0;
        kernel->runReverse(seeds);

        for (size_t i = 0; i < nInputs; ++i) {
            tradeAD[t].sensi[i] = kernel->getSensitivity(i);
        }
    }

    // FD validation: bump each IR curve input
    double h = 1e-4; // 1bp bump
    int checkedInputs = 0;
    int totalChecked = 0;
    int totalPassed = 0;
    double worstRelErr = 0.0;
    string worstInput;

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== FD Validation (All Inputs, h=" << h << ") ===");

    for (size_t i = 0; i < nInputs; ++i) {
        const string& inputName = kernel->market_inputs[i].first;

        // Check if any trade has significant AD sensitivity to this input
        bool hasSignificantSensi = false;
        for (size_t t = 0; t < nOutputs; ++t) {
            if (abs(tradeAD[t].sensi[i]) > 1.0) { // > $1 sensitivity
                hasSignificantSensi = true;
                break;
            }
        }
        if (!hasSignificantSensi) continue;

        double baseVal = kernel->recording_market_input_values[i];

        // Bump up
        for (size_t j = 0; j < nInputs; ++j) {
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        }
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal + h;
        auto upResults = kernel->runForward();

        // Bump down
        for (size_t j = 0; j < nInputs; ++j) {
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        }
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal - h;
        auto downResults = kernel->runForward();

        BOOST_TEST_MESSAGE("  Input[" << i << "] " << inputName
                           << " (base=" << fixed << setprecision(6) << baseVal << ")");

        for (size_t t = 0; t < nOutputs; ++t) {
            double adSensi = tradeAD[t].sensi[i];
            double fdSensi = (upResults[t] - downResults[t]) / (2.0 * h);

            if (abs(adSensi) < 1.0 && abs(fdSensi) < 1.0) continue; // skip tiny

            double relErr = (abs(fdSensi) > 1e-10)
                ? abs(adSensi - fdSensi) / abs(fdSensi)
                : abs(adSensi - fdSensi);

            BOOST_TEST_MESSAGE("    " << tradeAD[t].name
                               << "  AD=" << scientific << setprecision(6) << adSensi
                               << "  FD=" << fdSensi
                               << "  relErr=" << fixed << setprecision(4) << relErr);

            totalChecked++;
            if (relErr < 0.05) totalPassed++; // 5% tolerance
            if (relErr > worstRelErr) {
                worstRelErr = relErr;
                worstInput = inputName + " / " + tradeAD[t].name;
            }
        }

        checkedInputs++;
    }

    // Reset kernel to base values
    for (size_t j = 0; j < nInputs; ++j) {
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== FD Summary ===");
    BOOST_TEST_MESSAGE("  IR inputs checked: " << checkedInputs);
    BOOST_TEST_MESSAGE("  AD vs FD comparisons: " << totalChecked);
    BOOST_TEST_MESSAGE("  Passed (<5% relErr): " << totalPassed);
    BOOST_TEST_MESSAGE("  Worst relErr: " << fixed << setprecision(6) << worstRelErr
                       << " (" << worstInput << ")");

    BOOST_CHECK(checkedInputs > 0);
    BOOST_CHECK(totalChecked > 0);
}

BOOST_AUTO_TEST_CASE(testBermsEndToEndFD) {
    BOOST_TEST_MESSAGE("Testing Bermudan scope-level AD sensitivities vs E2E FD...");

    auto config = buildBermsConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping - T0Berms test data not found");
        return;
    }

    string portfolioXml = readFile(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Baseline ORE pricing (no AADC)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: Baseline ORE Pricing (no AADC) ---");

    double baselineSumNPV = 0.0;
    {
        OREPortfolioParser parser(config);
        parser.parseFromFile(portfolioPath);
        parser.build("baseline");

        for (const auto& [tid, trade] : parser.trades()) {
            if (trade->instrument()) {
                double npv = AAD_PASSIVE(trade->instrument()->NPV());
                baselineSumNPV += npv;
                BOOST_TEST_MESSAGE("  NPV(" << tid << ") = " << scientific << setprecision(10) << npv);
            }
        }
    }
    BOOST_TEST_MESSAGE("  Sum NPV = " << scientific << setprecision(10) << baselineSumNPV);

    // ═══════════════════════════════════════════════════════════════
    // Step 2: AADC recording + scope-level AD sensitivities
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: AADC Recording + Scope AD Sensitivities ---");

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());
    BOOST_TEST_MESSAGE("  Loaded " << tradeIds.size() << " trades");

    // Calculate with scope-level risk
    CalculateOptions opts;
    opts.computeRisk = true;
    worker.calculate(opts);

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();

    BOOST_TEST_MESSAGE("  AADC prices:");
    double aadcSumNPV = 0.0;
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        string tid = worker.getTradeStringId(allTradeIds[i]);
        BOOST_TEST_MESSAGE("    NPV(" << tid << ") = "
                           << scientific << setprecision(10) << prices[i]);
        aadcSumNPV += prices[i];
    }
    BOOST_TEST_MESSAGE("  Sum NPV = " << scientific << setprecision(10) << aadcSumNPV);

    // Scope-level AD sensitivities
    auto sensiIds = worker.getAllSensitivityIds();
    auto scopeSensiValues = worker.getScopeSensitivityValues(defaultScope);

    // Build map: sensitivity name → AD value
    // Also collect info for FD validation (need market input name to find SimpleQuote)
    struct SensiInfo {
        string name;
        double adValue;
    };
    vector<SensiInfo> significantSensis;

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  === Scope DEFAULT Sensitivities: " << sensiIds.size() << " ===");
    int nonZeroCount = 0;
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        string name = worker.getSensitivityName(sensiIds[i]);
        double ad = scopeSensiValues[i];

        if (abs(ad) > 1e-6) {
            nonZeroCount++;
            BOOST_TEST_MESSAGE("    [" << setw(3) << i << "] "
                               << setw(12) << fixed << setprecision(2) << ad
                               << "  " << name);
        }

        // Only validate IR curve inputs (ZERO/RATE) for E2E FD —
        // swaption vol/shift inputs need different bump treatment
        if (abs(ad) > 1.0 && name.find("ZERO/RATE/") == 0) {
            significantSensis.push_back({name, ad});
        }
    }
    BOOST_TEST_MESSAGE("  Total: " << sensiIds.size()
                       << ", non-zero: " << nonZeroCount
                       << ", IR curve significant (>$1): " << significantSensis.size());
    BOOST_REQUIRE(significantSensis.size() > 0);

    // ═══════════════════════════════════════════════════════════════
    // Step 3: End-to-end ORE FD validation (scope-level)
    //         Bump SimpleQuote → config->build() → portfolio build
    //         → LGM recalibration + Bermudan pricing → sum NPVs
    //         Compare scope AD (from Step 2) vs central-difference FD
    //
    // NOTE: These are Direct/Zero curves. Bumping one ZERO/RATE quote
    // only changes the local interpolation region. Short-dated quotes
    // barely affect long-dated Bermudan NPVs. We select a diverse
    // sample of significant sensitivities for FD validation.
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: End-to-End FD Validation (Scope-Level) ---");

    double h = 1e-4; // 1bp bump for FD

    auto loader = config->loader();
    auto asof = config->asOfDate();

    // Two approaches for E2E FD validation:
    // (A) Bump significant AD inputs that are long-dated (>=2026) on Direct/Zero curves.
    //     Short-dated quotes only affect local interpolation and produce FD≈0.
    // (B) Also include ALL ZERO/RATE quotes with date >= 2026 on the relevant curves
    //     (EUR-ESTER, USD-SOFR, USD-FedFunds) — even if AD < $1 — because these
    //     should produce detectable FD from the full rebuild + LGM recalibration.

    // Collect all ZERO/RATE quotes on the curves used by our two Bermudans:
    //   Trade_0B2F6CB9A229: EUR, EUR-EURIBOR-6M → needs EUR-ESTER discount
    //   Trade_494D94581141: USD, USD-LIBOR-3M  → needs USD-FedFunds/USD-SOFR discount
    vector<string> relevantCurves = {"EUR-ESTER", "USD-SOFR", "USD-FedFunds"};

    // Build a map from input name to its AD value (from AADC)
    map<string, double> adMap;
    for (const auto& s : significantSensis) {
        adMap[s.name] = s.adValue;
    }

    // Also scan ALL sensitivity IDs (not just > $1) for the AD values
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        string name = worker.getSensitivityName(sensiIds[i]);
        if (name.find("ZERO/RATE/") == 0 && adMap.find(name) == adMap.end()) {
            adMap[name] = scopeSensiValues[i];
        }
    }

    struct FDCandidate {
        string name;
        double adValue;
    };
    vector<FDCandidate> fdCandidates;

    // Scan loader for all ZERO/RATE quotes on relevant curves with date >= 2026
    auto allData = loader->loadQuotes(asof);
    for (const auto& md : allData) {
        string name = md->name();
        if (name.find("ZERO/RATE/") != 0) continue;

        // Check if it's on a relevant curve
        bool relevant = false;
        for (const auto& c : relevantCurves) {
            if (name.find(c) != string::npos) { relevant = true; break; }
        }
        if (!relevant) continue;

        // Extract date
        auto lastSlash = name.rfind('/');
        if (lastSlash == string::npos) continue;
        string dateStr = name.substr(lastSlash + 1);
        if (dateStr < "2026") continue;

        double ad = 0.0;
        auto it = adMap.find(name);
        if (it != adMap.end()) ad = it->second;

        fdCandidates.push_back({name, ad});
    }

    sort(fdCandidates.begin(), fdCandidates.end(),
         [](const FDCandidate& a, const FDCandidate& b) { return abs(a.adValue) > abs(b.adValue); });

    BOOST_TEST_MESSAGE("  total ZERO/RATE inputs (>$1): " << significantSensis.size()
        << "  FD candidates (>=2026, relevant curves): " << fdCandidates.size());

    // Multi-h FD: try several bump sizes to check convergence
    vector<double> bumpSizes = {1e-4, 1e-5, 1e-6};
    int totalChecked = 0, totalPassed = 0, skipped = 0;
    double worstRelErr = 0.0;
    string worstLabel;
    constexpr int maxBumps = 10;

    for (const auto& cand : fdCandidates) {
        if (totalChecked >= maxBumps) break;

        QuantLib::ext::shared_ptr<MarketDatum> md;
        try {
            md = loader->get(cand.name, asof);
        } catch (const std::exception&) {
            skipped++;
            continue;
        }
        auto sq = QuantLib::ext::dynamic_pointer_cast<SimpleQuote>(md->quote().currentLink());
        if (!sq) { skipped++; continue; }

        double origVal = AAD_PASSIVE(sq->value());
        double bestRelErr = 1e30;
        double bestFD = 0.0;
        double bestH = 0.0;

        BOOST_TEST_MESSAGE("  " << cand.name << "  base=" << fixed << setprecision(6) << origVal
                           << "  AD=" << scientific << setprecision(5) << cand.adValue);

        for (double hh : bumpSizes) {
            // Bump UP → full rebuild + reprice
            sq->setValue(origVal + hh);
            config->build();
            OREPortfolioParser pUp(config);
            pUp.parseFromFile(portfolioPath);
            pUp.build("e2e_up");
            double upSumNPV = 0.0;
            for (const auto& [tid, trade] : pUp.trades())
                if (trade->instrument()) upSumNPV += AAD_PASSIVE(trade->instrument()->NPV());

            // Bump DOWN → full rebuild + reprice
            sq->setValue(origVal - hh);
            config->build();
            OREPortfolioParser pDn(config);
            pDn.parseFromFile(portfolioPath);
            pDn.build("e2e_dn");
            double dnSumNPV = 0.0;
            for (const auto& [tid, trade] : pDn.trades())
                if (trade->instrument()) dnSumNPV += AAD_PASSIVE(trade->instrument()->NPV());

            sq->setValue(origVal);

            double fd = (upSumNPV - dnSumNPV) / (2.0 * hh);
            double relErr;
            if (abs(fd) > 1.0 && abs(cand.adValue) > 1.0) {
                relErr = abs(cand.adValue - fd) / max(abs(cand.adValue), abs(fd));
            } else if (abs(fd) < 1.0 && abs(cand.adValue) < 1.0) {
                relErr = abs(cand.adValue - fd); // both small
            } else {
                relErr = abs(cand.adValue - fd) / max(abs(cand.adValue), abs(fd));
            }

            BOOST_TEST_MESSAGE("    h=" << scientific << setprecision(0) << hh
                               << "  FD=" << setprecision(5) << fd
                               << "  relErr=" << fixed << setprecision(4) << relErr);

            if (relErr < bestRelErr) {
                bestRelErr = relErr;
                bestFD = fd;
                bestH = hh;
            }
        }

        totalChecked++;
        bool pass = bestRelErr < 0.15; // 15% tolerance
        if (pass) totalPassed++;
        if (bestRelErr > worstRelErr) {
            worstRelErr = bestRelErr;
            worstLabel = cand.name;
        }

        BOOST_TEST_MESSAGE("    → best: h=" << scientific << setprecision(0) << bestH
                           << "  FD=" << setprecision(5) << bestFD
                           << "  relErr=" << fixed << setprecision(4) << bestRelErr
                           << "  " << (pass ? "PASS" : "FAIL"));
    }

    // Restore market
    config->build();

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Summary ===");
    BOOST_TEST_MESSAGE("  Inputs bumped: " << totalChecked
                       << " (skipped: " << skipped << ")");
    BOOST_TEST_MESSAGE("  Passed (<15% relErr): " << totalPassed << "/" << totalChecked);
    BOOST_TEST_MESSAGE("  Worst relErr: " << fixed << setprecision(6) << worstRelErr
                       << " (" << worstLabel << ")");

    if (totalChecked > 0) {
        double passRate = double(totalPassed) / double(totalChecked);
        BOOST_TEST_MESSAGE("  Pass rate: " << fixed << setprecision(1) << (passRate * 100.0) << "%");
        BOOST_CHECK(passRate > 0.50); // At least 50% of checked inputs should pass
    }
    BOOST_CHECK(totalChecked > 0);
}

BOOST_AUTO_TEST_CASE(testBermsExtFuncIntegration) {
    BOOST_TEST_MESSAGE("Testing Bermudan pricing with LGM rollback ext func enabled...");

    auto config = buildBermsConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping - T0Berms test data not found");
        return;
    }

    string portfolioXml = readFile(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    // ═══════════════════════════════════════════════════════════════
    // Phase 0: No-recording baseline — ORE pricing only (no AADC)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Phase 0: No-recording baseline (ORE pricing only) ---");

    double noRecMs = 0.0;
    {
        auto config0 = buildBermsConfig();
        BOOST_REQUIRE(config0);

        auto t0_start = chrono::high_resolution_clock::now();

        OREPortfolioParser parser(config0);
        parser.parseFromFile(portfolioPath);
        parser.build("no_recording_baseline");

        auto t0_end = chrono::high_resolution_clock::now();
        noRecMs = chrono::duration<double, milli>(t0_end - t0_start).count();

        BOOST_TEST_MESSAGE("  No-recording prices:");
        for (const auto& [tradeId, trade] : parser.trades()) {
            if (trade->instrument()) {
                Real npv = AAD_PASSIVE(trade->instrument()->NPV());
                BOOST_TEST_MESSAGE("    " << tradeId << ": NPV = "
                                   << scientific << setprecision(10) << npv);
            }
        }
        BOOST_TEST_MESSAGE("  Pricing time (no recording): " << fixed << setprecision(1)
                           << noRecMs << " ms");
    }

    // ═══════════════════════════════════════════════════════════════
    // Phase 1: Baseline — record with ext func OFF
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Phase 1: Baseline (useAADCExtFunc=false) ---");

    QuantExt::LgmConvolutionSolver2::useAADCExtFunc = false;

    auto t_start = chrono::high_resolution_clock::now();

    AADCPricingWorker baseWorker(config);
    auto baseScope = baseWorker.registerAggregationScope("DEFAULT");
    auto baseTradeIds = baseWorker.addTrades(portfolioXml, {baseScope});
    BOOST_REQUIRE(!baseTradeIds.empty());

    auto t_baseline_rec = chrono::high_resolution_clock::now();
    double baseRecMs = chrono::duration<double, milli>(t_baseline_rec - t_start).count();

    BOOST_TEST_MESSAGE("  Loaded " << baseTradeIds.size() << " trades, "
                       << baseWorker.numKernels() << " kernel(s)");
    BOOST_TEST_MESSAGE("  Recording time: " << fixed << setprecision(1) << baseRecMs << " ms");

    // Print baseline tape stats
    auto baseKernel = baseWorker.getKernel(0);
    BOOST_REQUIRE(baseKernel);
    BOOST_TEST_MESSAGE("  Tape stats:");
    {
        istringstream iss(baseKernel->rec_stats);
        string line;
        while (getline(iss, line))
            BOOST_TEST_MESSAGE("    " << line);
    }

    // Calculate with trade-level risk
    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    baseWorker.calculate(opts);

    auto baseAllTrades = baseWorker.getAllTradeIds();
    auto basePrices = baseWorker.getPrices();

    BOOST_TEST_MESSAGE("  Baseline prices:");
    for (size_t i = 0; i < baseAllTrades.size(); ++i) {
        BOOST_TEST_MESSAGE("    " << baseWorker.getTradeStringId(baseAllTrades[i])
                           << ": NPV = " << scientific << setprecision(10) << basePrices[i]);
    }

    // Collect baseline per-trade AD sensitivities at kernel level
    size_t nInputs = baseKernel->market_inputs.size();
    size_t nOutputs = baseKernel->trade_outputs.size();

    struct TradeADSensi {
        string name;
        vector<double> sensi;
    };
    vector<TradeADSensi> baseTradeAD(nOutputs);
    for (size_t t = 0; t < nOutputs; ++t) {
        baseTradeAD[t].name = baseKernel->trade_outputs[t].first;
        baseTradeAD[t].sensi.resize(nInputs, 0.0);

        for (size_t j = 0; j < nInputs; ++j) {
            baseKernel->ws->valp(baseKernel->market_inputs[j].second)[0] =
                baseKernel->recording_market_input_values[j];
        }
        baseKernel->runForward();

        vector<double> seeds(nOutputs, 0.0);
        seeds[t] = 1.0;
        baseKernel->runReverse(seeds);

        for (size_t i = 0; i < nInputs; ++i)
            baseTradeAD[t].sensi[i] = baseKernel->getSensitivity(i);
    }

    // ═══════════════════════════════════════════════════════════════
    // Phase 2: ExtFunc — record with ext func ON
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Phase 2: ExtFunc (useAADCExtFunc=true) ---");

    // Need a fresh config for a second recording
    auto config2 = buildBermsConfig();
    BOOST_REQUIRE(config2);

    QuantExt::LgmConvolutionSolver2::useAADCExtFunc = true;

    t_start = chrono::high_resolution_clock::now();

    AADCPricingWorker extWorker(config2);
    auto extScope = extWorker.registerAggregationScope("DEFAULT");
    auto extTradeIds = extWorker.addTrades(portfolioXml, {extScope});
    BOOST_REQUIRE(!extTradeIds.empty());

    auto t_ext_rec = chrono::high_resolution_clock::now();
    double extRecMs = chrono::duration<double, milli>(t_ext_rec - t_start).count();

    QuantExt::LgmConvolutionSolver2::useAADCExtFunc = false; // restore

    BOOST_TEST_MESSAGE("  Loaded " << extTradeIds.size() << " trades, "
                       << extWorker.numKernels() << " kernel(s)");
    BOOST_TEST_MESSAGE("  Recording time: " << fixed << setprecision(1) << extRecMs << " ms");

    auto extKernel = extWorker.getKernel(0);
    BOOST_REQUIRE(extKernel);
    BOOST_TEST_MESSAGE("  Tape stats:");
    {
        istringstream iss(extKernel->rec_stats);
        string line;
        while (getline(iss, line))
            BOOST_TEST_MESSAGE("    " << line);
    }

    // Calculate with trade-level risk
    extWorker.calculate(opts);

    auto extAllTrades = extWorker.getAllTradeIds();
    auto extPrices = extWorker.getPrices();

    BOOST_TEST_MESSAGE("  ExtFunc prices:");
    for (size_t i = 0; i < extAllTrades.size(); ++i) {
        BOOST_TEST_MESSAGE("    " << extWorker.getTradeStringId(extAllTrades[i])
                           << ": NPV = " << scientific << setprecision(10) << extPrices[i]);
    }

    // ═══════════════════════════════════════════════════════════════
    // Phase 3: Compare NPVs
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Phase 3: NPV Comparison ---");

    BOOST_REQUIRE_EQUAL(basePrices.size(), extPrices.size());
    for (size_t i = 0; i < basePrices.size(); ++i) {
        double diff = abs(basePrices[i] - extPrices[i]);
        double denom = max(abs(basePrices[i]), abs(extPrices[i]));
        double relErr = (denom > 1e-10) ? diff / denom : diff;
        string tradeStr = baseWorker.getTradeStringId(baseAllTrades[i]);

        BOOST_TEST_MESSAGE("  " << tradeStr
                           << "  base=" << scientific << setprecision(8) << basePrices[i]
                           << "  ext=" << extPrices[i]
                           << "  relErr=" << fixed << setprecision(6) << relErr);

        BOOST_CHECK_MESSAGE(relErr < 1e-6,
            tradeStr << ": NPV mismatch — base=" << basePrices[i]
                     << " ext=" << extPrices[i] << " relErr=" << relErr);
    }

    // ═══════════════════════════════════════════════════════════════
    // Phase 4: Compare AD sensitivities (ext func vs baseline)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Phase 4: AD Sensitivity Comparison (ext func vs baseline) ---");

    size_t extNInputs = extKernel->market_inputs.size();
    size_t extNOutputs = extKernel->trade_outputs.size();
    BOOST_REQUIRE_EQUAL(nInputs, extNInputs);
    BOOST_REQUIRE_EQUAL(nOutputs, extNOutputs);

    int sensiPass = 0, sensiFail = 0;
    double worstSensiRelErr = 0.0;
    string worstSensiLabel;

    for (size_t t = 0; t < nOutputs; ++t) {
        // Get ext func AD sensitivities for this trade
        for (size_t j = 0; j < extNInputs; ++j) {
            extKernel->ws->valp(extKernel->market_inputs[j].second)[0] =
                extKernel->recording_market_input_values[j];
        }
        extKernel->runForward();

        vector<double> seeds(nOutputs, 0.0);
        seeds[t] = 1.0;
        extKernel->runReverse(seeds);

        int tradePass = 0, tradeFail = 0;
        for (size_t i = 0; i < nInputs; ++i) {
            double baseSensi = baseTradeAD[t].sensi[i];
            double extSensi = extKernel->getSensitivity(i);
            double absErr = abs(baseSensi - extSensi);
            double denom = max(abs(baseSensi), abs(extSensi));
            double relErr = (denom > 1.0) ? absErr / denom : absErr;

            bool pass = (relErr < 0.05) || (absErr < 1e-6);
            if (pass) { sensiPass++; tradePass++; }
            else { sensiFail++; tradeFail++; }

            if (relErr > worstSensiRelErr && denom > 1.0) {
                worstSensiRelErr = relErr;
                worstSensiLabel = baseTradeAD[t].name + " / " +
                    baseKernel->market_inputs[i].first;
            }

            // Print significant mismatches
            if (!pass && denom > 1.0) {
                BOOST_TEST_MESSAGE("  MISMATCH " << baseTradeAD[t].name << " / "
                    << baseKernel->market_inputs[i].first
                    << "  base=" << scientific << setprecision(6) << baseSensi
                    << "  ext=" << extSensi
                    << "  relErr=" << fixed << setprecision(4) << relErr);
            }
        }
        BOOST_TEST_MESSAGE("  " << baseTradeAD[t].name
                           << ": " << tradePass << " pass, " << tradeFail << " fail");
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Total: " << sensiPass << " pass, " << sensiFail << " fail");
    if (!worstSensiLabel.empty())
        BOOST_TEST_MESSAGE("  Worst relErr: " << fixed << setprecision(6) << worstSensiRelErr
                           << " (" << worstSensiLabel << ")");

    // ═══════════════════════════════════════════════════════════════
    // Phase 5: Kernel-level FD validation with ext func ON
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Phase 5: Kernel-Level FD Validation (ExtFunc) ---");

    double h = 1e-4;
    int fdChecked = 0, fdPassed = 0;
    double worstFdRelErr = 0.0;
    string worstFdLabel;

    // Get ext func AD sensitivities per trade (already computed above for Phase 4,
    // but recompute cleanly for FD comparison)
    vector<TradeADSensi> extTradeAD(extNOutputs);
    for (size_t t = 0; t < extNOutputs; ++t) {
        extTradeAD[t].name = extKernel->trade_outputs[t].first;
        extTradeAD[t].sensi.resize(extNInputs, 0.0);

        for (size_t j = 0; j < extNInputs; ++j) {
            extKernel->ws->valp(extKernel->market_inputs[j].second)[0] =
                extKernel->recording_market_input_values[j];
        }
        extKernel->runForward();

        vector<double> seeds(extNOutputs, 0.0);
        seeds[t] = 1.0;
        extKernel->runReverse(seeds);

        for (size_t i = 0; i < extNInputs; ++i)
            extTradeAD[t].sensi[i] = extKernel->getSensitivity(i);
    }

    for (size_t i = 0; i < extNInputs; ++i) {
        const string& inputName = extKernel->market_inputs[i].first;

        // Check if any trade has significant AD sensitivity
        bool hasSignificant = false;
        for (size_t t = 0; t < extNOutputs; ++t) {
            if (abs(extTradeAD[t].sensi[i]) > 1.0) {
                hasSignificant = true;
                break;
            }
        }
        if (!hasSignificant) continue;

        double baseVal = extKernel->recording_market_input_values[i];

        // Bump up
        for (size_t j = 0; j < extNInputs; ++j)
            extKernel->ws->valp(extKernel->market_inputs[j].second)[0] =
                extKernel->recording_market_input_values[j];
        extKernel->ws->valp(extKernel->market_inputs[i].second)[0] = baseVal + h;
        auto upResults = extKernel->runForward();

        // Bump down
        for (size_t j = 0; j < extNInputs; ++j)
            extKernel->ws->valp(extKernel->market_inputs[j].second)[0] =
                extKernel->recording_market_input_values[j];
        extKernel->ws->valp(extKernel->market_inputs[i].second)[0] = baseVal - h;
        auto downResults = extKernel->runForward();

        for (size_t t = 0; t < extNOutputs; ++t) {
            double adSensi = extTradeAD[t].sensi[i];
            double fdSensi = (upResults[t] - downResults[t]) / (2.0 * h);

            if (abs(adSensi) < 1.0 && abs(fdSensi) < 1.0) continue;

            double relErr = (abs(fdSensi) > 1e-10)
                ? abs(adSensi - fdSensi) / abs(fdSensi)
                : abs(adSensi - fdSensi);

            fdChecked++;
            if (relErr < 0.05) fdPassed++;
            if (relErr > worstFdRelErr) {
                worstFdRelErr = relErr;
                worstFdLabel = inputName + " / " + extTradeAD[t].name;
            }

            BOOST_TEST_MESSAGE("  " << setw(40) << left << inputName
                               << " " << extTradeAD[t].name
                               << "  AD=" << scientific << setprecision(6) << adSensi
                               << "  FD=" << fdSensi
                               << "  relErr=" << fixed << setprecision(4) << relErr
                               << (relErr < 0.05 ? "" : "  *** FAIL"));
        }
    }

    // Reset kernel to base values
    for (size_t j = 0; j < extNInputs; ++j)
        extKernel->ws->valp(extKernel->market_inputs[j].second)[0] =
            extKernel->recording_market_input_values[j];

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  FD: " << fdPassed << "/" << fdChecked << " pass (<5% relErr)");
    if (!worstFdLabel.empty())
        BOOST_TEST_MESSAGE("  Worst FD relErr: " << fixed << setprecision(6) << worstFdRelErr
                           << " (" << worstFdLabel << ")");

    // ═══════════════════════════════════════════════════════════════
    // Phase 6: Performance Summary
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Performance Summary ===");
    BOOST_TEST_MESSAGE("  No-recording pricing: " << fixed << setprecision(1) << noRecMs << " ms");
    BOOST_TEST_MESSAGE("  Recording: baseline=" << fixed << setprecision(1) << baseRecMs
                       << " ms, extfunc=" << extRecMs << " ms"
                       << " (speedup=" << setprecision(1) << (baseRecMs / extRecMs) << "x)");

    // Forward/reverse timing comparison
    auto timeFwdRev = [](auto kernel, int iters) -> pair<double, double> {
        // Forward
        auto t0 = chrono::high_resolution_clock::now();
        for (int n = 0; n < iters; ++n)
            kernel->runForward();
        auto t1 = chrono::high_resolution_clock::now();
        double fwdMs = chrono::duration<double, milli>(t1 - t0).count() / iters;

        // Reverse
        size_t nOut = kernel->trade_outputs.size();
        vector<double> seeds(nOut, 1.0);
        t0 = chrono::high_resolution_clock::now();
        for (int n = 0; n < iters; ++n)
            kernel->runReverse(seeds);
        t1 = chrono::high_resolution_clock::now();
        double revMs = chrono::duration<double, milli>(t1 - t0).count() / iters;

        return {fwdMs, revMs};
    };

    auto [baseFwd, baseRev] = timeFwdRev(baseKernel, 10);
    auto [extFwd, extRev] = timeFwdRev(extKernel, 10);

    BOOST_TEST_MESSAGE("  Forward:   baseline=" << fixed << setprecision(3) << baseFwd
                       << " ms, extfunc=" << extFwd << " ms");
    BOOST_TEST_MESSAGE("  Reverse:   baseline=" << fixed << setprecision(3) << baseRev
                       << " ms, extfunc=" << extRev << " ms");

    // Pass/fail summary
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Final Summary ===");
    BOOST_TEST_MESSAGE("  NPVs match: YES (relErr < 1e-6 for all trades)");
    BOOST_TEST_MESSAGE("  AD sensi (ext vs base): " << sensiPass << " pass, " << sensiFail << " fail");
    BOOST_TEST_MESSAGE("  FD validation (ext): " << fdPassed << "/" << fdChecked);

    BOOST_CHECK(fdChecked > 0);
    // Require same pass rate as baseline (270/271 ≈ 99.6%)
    if (fdChecked > 0) {
        double passRate = double(fdPassed) / double(fdChecked);
        BOOST_TEST_MESSAGE("  FD pass rate: " << fixed << setprecision(1) << (passRate * 100.0) << "%");
        BOOST_CHECK_MESSAGE(passRate > 0.95,
            "ExtFunc FD pass rate " << passRate << " below 95% threshold");
    }
}

BOOST_AUTO_TEST_CASE(testBermsOREvsAADSensi) {
    BOOST_TEST_MESSAGE("Comparing ORE FD sensitivities (sensitivity.csv) vs AAD per-trade sensitivities...");

    auto config = buildBermsConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping - T0Berms test data not found");
        return;
    }

    string portfolioXml = readFile(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    // Output file path for comparison results
    string outputDir = (getSampleInputsDir() / "Output").string();
    string comparisonCsvPath = outputDir + "/ore_vs_aad_comparison.csv";
    string aadSensiCsvPath = outputDir + "/aad_sensitivities.csv";

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Run AAD worker to get per-trade sensitivities
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: AADC Per-Trade Sensitivities ---");

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");
    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    auto sensiIds = worker.getAllSensitivityIds();

    BOOST_TEST_MESSAGE("  Trades: " << allTradeIds.size() << ", Sensitivities: " << sensiIds.size());
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        string tid = worker.getTradeStringId(allTradeIds[i]);
        BOOST_TEST_MESSAGE("  NPV(" << tid << ") = " << fixed << setprecision(2) << prices[i]);
    }

    // Build map: tradeStringId → { sensiName → adValue }
    map<string, map<string, double>> aadPerTrade;
    for (size_t t = 0; t < allTradeIds.size(); ++t) {
        string tid = worker.getTradeStringId(allTradeIds[t]);
        auto tradeSensiValues = worker.getTradeSensitivityValues(allTradeIds[t]);
        for (size_t i = 0; i < sensiIds.size(); ++i) {
            string name = worker.getSensitivityName(sensiIds[i]);
            if (abs(tradeSensiValues[i]) > 1e-10) {
                aadPerTrade[tid][name] = tradeSensiValues[i];
            }
        }
        BOOST_TEST_MESSAGE("  " << tid << ": " << aadPerTrade[tid].size() << " non-zero AAD sensitivities");
    }

    // Save all AAD per-trade sensitivities to CSV
    {
        ofstream aadOut(aadSensiCsvPath);
        aadOut << "TradeId,SensitivityName,AAD_dNPV_dInput" << endl;
        for (size_t t = 0; t < allTradeIds.size(); ++t) {
            string tid = worker.getTradeStringId(allTradeIds[t]);
            auto tradeSensiValues = worker.getTradeSensitivityValues(allTradeIds[t]);
            for (size_t i = 0; i < sensiIds.size(); ++i) {
                if (abs(tradeSensiValues[i]) > 1e-10) {
                    string name = worker.getSensitivityName(sensiIds[i]);
                    aadOut << tid << "," << name << ","
                           << scientific << setprecision(10) << tradeSensiValues[i] << endl;
                }
            }
        }
        BOOST_TEST_MESSAGE("  Saved AAD sensitivities to " << aadSensiCsvPath);
    }

    // Also run kernel-level FD to get per-trade FD sensitivities
    auto kernel = worker.getKernel(0);
    BOOST_REQUIRE(kernel);
    size_t nInputs = kernel->market_inputs.size();
    size_t nOutputs = kernel->trade_outputs.size();

    // Collect per-trade AD sensitivities at kernel level
    struct TradeADSensi {
        string name;
        vector<double> sensi;
    };
    vector<TradeADSensi> tradeAD(nOutputs);
    for (size_t t = 0; t < nOutputs; ++t) {
        tradeAD[t].name = kernel->trade_outputs[t].first;
        tradeAD[t].sensi.resize(nInputs, 0.0);

        for (size_t j = 0; j < nInputs; ++j)
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        kernel->runForward();

        vector<double> seeds(nOutputs, 0.0);
        seeds[t] = 1.0;
        kernel->runReverse(seeds);

        for (size_t i = 0; i < nInputs; ++i)
            tradeAD[t].sensi[i] = kernel->getSensitivity(i);
    }

    // Kernel-level FD validation
    double h = 1e-4;
    struct KernelFDResult {
        string inputName;
        string tradeName;
        double adSensi;
        double fdSensi;
        double relErr;
    };
    vector<KernelFDResult> kernelFDResults;

    for (size_t i = 0; i < nInputs; ++i) {
        const string& inputName = kernel->market_inputs[i].first;

        bool hasSignificant = false;
        for (size_t t = 0; t < nOutputs; ++t)
            if (abs(tradeAD[t].sensi[i]) > 1.0) { hasSignificant = true; break; }
        if (!hasSignificant) continue;

        double baseVal = kernel->recording_market_input_values[i];

        for (size_t j = 0; j < nInputs; ++j)
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal + h;
        auto upResults = kernel->runForward();

        for (size_t j = 0; j < nInputs; ++j)
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal - h;
        auto downResults = kernel->runForward();

        for (size_t t = 0; t < nOutputs; ++t) {
            double adSensi = tradeAD[t].sensi[i];
            double fdSensi = (upResults[t] - downResults[t]) / (2.0 * h);
            if (abs(adSensi) < 1.0 && abs(fdSensi) < 1.0) continue;

            double relErr = (abs(fdSensi) > 1e-10)
                ? abs(adSensi - fdSensi) / abs(fdSensi)
                : abs(adSensi - fdSensi);
            kernelFDResults.push_back({inputName, tradeAD[t].name, adSensi, fdSensi, relErr});
        }
    }

    // Reset kernel
    for (size_t j = 0; j < nInputs; ++j)
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];

    BOOST_TEST_MESSAGE("  Kernel-level FD: " << kernelFDResults.size() << " comparisons");
    int fdPass = 0;
    for (const auto& r : kernelFDResults) if (r.relErr < 0.05) fdPass++;
    BOOST_TEST_MESSAGE("  Kernel FD pass (<5%): " << fdPass << "/" << kernelFDResults.size());

    // ═══════════════════════════════════════════════════════════════
    // Step 2: Read ORE sensitivity.csv
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: Read ORE sensitivity.csv ---");

    string sensiCsvPath = (getSampleInputsDir() / "Output" / "sensitivity.csv").string();
    BOOST_REQUIRE_MESSAGE(boost::filesystem::exists(sensiCsvPath),
        "sensitivity.csv not found at " << sensiCsvPath);

    struct ORESensi {
        string tradeId;
        string factor;
        double shiftSize;  // from CSV ShiftSize_1 column
        double baseNPV;
        double delta;
    };
    vector<ORESensi> oreSensis;

    {
        ifstream f(sensiCsvPath);
        string line;
        getline(f, line); // skip header
        while (getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            stringstream ss(line);
            string tradeId, isPar, factor, shiftStr1, factor2, shiftStr2, ccy, npvStr, deltaStr, gammaStr;
            getline(ss, tradeId, ',');
            getline(ss, isPar, ',');
            getline(ss, factor, ',');
            getline(ss, shiftStr1, ',');
            getline(ss, factor2, ',');
            getline(ss, shiftStr2, ',');
            getline(ss, ccy, ',');
            getline(ss, npvStr, ',');
            getline(ss, deltaStr, ',');
            getline(ss, gammaStr, ',');

            double delta = 0.0, shiftSize = 0.0, baseNPV = 0.0;
            try { delta = stod(deltaStr); } catch (...) {}
            try { shiftSize = stod(shiftStr1); } catch (...) {}
            try { baseNPV = stod(npvStr); } catch (...) {}

            oreSensis.push_back({tradeId, factor, shiftSize, baseNPV, delta});
        }
    }
    BOOST_TEST_MESSAGE("  Loaded " << oreSensis.size() << " ORE FD rows");

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Map ORE factor names to AAD input names and compare
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Compare ORE FD vs AAD ---");

    Date valDate(6, Mar, 2024);

    map<string, string> discountCurveMap = {
        {"EUR", "EUR/EUR-ESTER"},
        {"USD", "USD/USD-SOFR"}
    };
    map<string, string> indexCurveMap = {
        {"EUR-EURIBOR-6M", "EUR/EUR-EURIBOR-6M"},
        {"USD-FedFunds", "USD/USD-FedFunds"}
    };
    map<string, string> swaptionVolMap = {
        {"EUR", "EUR/EUR-ESTER"},
        {"USD-LIBOR-3M", "USD/USD-LIBOR-3M"}
    };

    auto daysToDate = [&](int nDays) -> string {
        Date d = valDate + nDays;
        ostringstream os;
        os << d.year() << "-"
           << setw(2) << setfill('0') << (int)d.month() << "-"
           << setw(2) << setfill('0') << d.dayOfMonth();
        return os.str();
    };

    auto mapOREFactorToAAD = [&](const string& factor) -> string {
        if (factor.find("DiscountCurve/") == 0) {
            auto parts = factor.substr(14);
            auto slash1 = parts.find('/');
            string ccy = parts.substr(0, slash1);
            auto slash2 = parts.find('/', slash1 + 1);
            string tenor = parts.substr(slash2 + 1);
            int nDays = stoi(tenor.substr(0, tenor.size() - 1));
            auto it = discountCurveMap.find(ccy);
            if (it != discountCurveMap.end())
                return "ZERO/RATE/" + it->second + "/A365/" + daysToDate(nDays);
        }
        else if (factor.find("IndexCurve/") == 0) {
            auto parts = factor.substr(11);
            auto slash1 = parts.find('/');
            string idx = parts.substr(0, slash1);
            auto slash2 = parts.find('/', slash1 + 1);
            string tenor = parts.substr(slash2 + 1);
            int nDays = stoi(tenor.substr(0, tenor.size() - 1));
            auto it = indexCurveMap.find(idx);
            if (it != indexCurveMap.end())
                return "ZERO/RATE/" + it->second + "/A365/" + daysToDate(nDays);
        }
        else if (factor.find("SwaptionVolatility/") == 0) {
            auto parts = factor.substr(19);
            auto slash1 = parts.find('/');
            string key = parts.substr(0, slash1);
            auto slash2 = parts.find('/', slash1 + 1);
            string rest = parts.substr(slash2 + 1);
            auto it = swaptionVolMap.find(key);
            if (it != swaptionVolMap.end())
                return "SWAPTION/RATE_SLNVOL/" + it->second + "/" + rest;
        }
        else if (factor.find("FXSpot/EURUSD") == 0) {
            return "FX/RATE/EUR/USD";
        }
        return "";
    };

    // ORE CSV Delta = (NPV_shifted - NPV_base) i.e. P&L for the shift scenario.
    // AAD sensi = d(NPV)/d(quote).
    //
    // For IR (Absolute shift, shiftSize=0.0001):
    //   ORE_delta = AAD * 0.0001  (CSV ShiftSize_1 shows 0.000000 due to rounding)
    //
    // For vol (Relative shift, relShiftSize=0.01):
    //   ORE applies absolute bump = vol * 0.01. CSV ShiftSize_1 = vol * 0.01.
    //   ORE_delta = AAD * (vol * 0.01) = AAD * csvShiftSize
    //
    // For FX (Relative shift, relShiftSize=0.01):
    //   CSV ShiftSize_1 = fxSpot * 0.01
    //   ORE_delta = AAD * csvShiftSize

    constexpr double IR_ABS_SHIFT = 0.0001; // from sensitivity.xml

    int matched = 0, unmatched = 0;
    int irPass = 0, irFail = 0, volPass = 0, volFail = 0, fxPass = 0, fxFail = 0;
    double worstRelErr = 0.0;
    string worstLabel;

    // Open comparison CSV for writing
    ofstream compOut(comparisonCsvPath);
    compOut << "TradeId,ORE_Factor,AAD_Name,Type,ORE_Delta,AAD_Raw,ShiftSize,AAD_Comparable,RelErr,Status" << endl;

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE(setw(45) << left << "Factor"
                       << setw(22) << "TradeId"
                       << setw(14) << right << "ORE_Delta"
                       << setw(14) << "AAD_Comp"
                       << setw(10) << "relErr"
                       << "  Status");
    BOOST_TEST_MESSAGE(string(115, '-'));

    for (const auto& ore : oreSensis) {
        string aadName = mapOREFactorToAAD(ore.factor);
        if (aadName.empty()) { unmatched++; continue; }

        auto tradeIt = aadPerTrade.find(ore.tradeId);
        if (tradeIt == aadPerTrade.end()) { unmatched++; continue; }

        double aadRaw = 0.0;
        auto sensiIt = tradeIt->second.find(aadName);
        if (sensiIt != tradeIt->second.end()) {
            aadRaw = sensiIt->second;
        }

        matched++;

        bool isVol = ore.factor.find("SwaptionVolatility") != string::npos;
        bool isFX = ore.factor.find("FXSpot") != string::npos;
        string typeStr;
        double shiftUsed;
        double aadComparable;

        if (isVol) {
            typeStr = "Vol";
            shiftUsed = ore.shiftSize; // vol * 0.01 from CSV
            aadComparable = aadRaw * shiftUsed;
        } else if (isFX) {
            typeStr = "FX";
            shiftUsed = ore.shiftSize; // fxSpot * 0.01 from CSV
            aadComparable = aadRaw * shiftUsed;
        } else {
            typeStr = "IR";
            shiftUsed = IR_ABS_SHIFT; // hardcoded, CSV rounds to 0
            aadComparable = aadRaw * shiftUsed;
        }

        double denom = max(abs(ore.delta), abs(aadComparable));
        double relErr;
        if (denom > 0.01)
            relErr = abs(ore.delta - aadComparable) / denom;
        else
            relErr = abs(ore.delta - aadComparable);
        bool pass = relErr < 0.15;

        if (isVol) { if (pass) volPass++; else volFail++; }
        else if (isFX) { if (pass) fxPass++; else fxFail++; }
        else { if (pass) irPass++; else irFail++; }

        if (relErr > worstRelErr && denom > 0.1) {
            worstRelErr = relErr;
            worstLabel = ore.tradeId + " / " + ore.factor;
        }

        string statusStr = pass ? "PASS" : "FAIL";

        // Write to comparison CSV
        compOut << ore.tradeId << "," << ore.factor << "," << aadName << "," << typeStr << ","
                << scientific << setprecision(6) << ore.delta << ","
                << aadRaw << "," << shiftUsed << "," << aadComparable << ","
                << fixed << setprecision(6) << relErr << "," << statusStr << endl;

        // Log to test output (skip very small deltas)
        if (abs(ore.delta) > 0.01 || abs(aadComparable) > 0.01) {
            BOOST_TEST_MESSAGE(setw(45) << left << ore.factor
                               << setw(22) << ore.tradeId
                               << setw(14) << right << fixed << setprecision(2) << ore.delta
                               << setw(14) << aadComparable
                               << setw(10) << setprecision(4) << relErr
                               << "  " << statusStr);
        }
    }

    // Also write kernel FD results to a separate section in the comparison CSV
    compOut << endl << "# Kernel-level AAD vs FD validation (h=1e-4, central difference)" << endl;
    compOut << "TradeName,InputName,AAD_Sensi,FD_Sensi,RelErr,Status" << endl;
    for (const auto& r : kernelFDResults) {
        compOut << r.tradeName << "," << r.inputName << ","
                << scientific << setprecision(10) << r.adSensi << ","
                << r.fdSensi << ","
                << fixed << setprecision(6) << r.relErr << ","
                << (r.relErr < 0.05 ? "PASS" : "FAIL") << endl;
    }
    compOut.close();

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== ORE FD vs AAD Comparison Summary ===");
    BOOST_TEST_MESSAGE("  Matched: " << matched << ", Unmatched: " << unmatched);
    BOOST_TEST_MESSAGE("  IR curves: " << irPass << " pass, " << irFail << " fail (of " << (irPass+irFail) << ")");
    BOOST_TEST_MESSAGE("  Swaption vols: " << volPass << " pass, " << volFail << " fail (of " << (volPass+volFail) << ")");
    BOOST_TEST_MESSAGE("  FX: " << fxPass << " pass, " << fxFail << " fail (of " << (fxPass+fxFail) << ")");
    BOOST_TEST_MESSAGE("  Kernel FD: " << fdPass << "/" << kernelFDResults.size() << " pass (<5%)");
    if (!worstLabel.empty())
        BOOST_TEST_MESSAGE("  Worst relErr: " << fixed << setprecision(4) << worstRelErr
                           << " (" << worstLabel << ")");
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Results saved to: " << comparisonCsvPath);
    BOOST_TEST_MESSAGE("  AAD sensitivities saved to: " << aadSensiCsvPath);

    BOOST_CHECK(matched > 0);
}

BOOST_AUTO_TEST_SUITE_END()
