/*
 * DiscountBondProbe validation test.
 * Validates AAD sensitivity correctness for the simplest possible instrument:
 * a zero-coupon bond returning DF(maturity) * notional.
 *
 * Expected: only 2 non-zero AAD sensitivities (the curve nodes bracketing
 * the maturity date in the LogLinear DF interpolation).
 */

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "AADCPricingWorker.hpp"
#include "OREConfig.hpp"
#include "OREPortfolioParser.hpp"
#include <orea/app/initbuilders.hpp>
#include <orea/scenario/sensitivityscenariodata.hpp>
#include <qle/termstructures/interpolateddiscountcurve2.hpp>

#include <ql/time/date.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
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

BOOST_AUTO_TEST_SUITE(DiscountBondProbeSuite)

namespace {
    boost::filesystem::path getSampleInputsDir() {
        boost::filesystem::path testPath(__FILE__);
        return testPath.parent_path().parent_path()
               / "testdata" / "berms";
    }

    QuantLib::ext::shared_ptr<OREConfig> buildConfig() {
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

    // Build a portfolio XML containing only the DiscountBondProbe trade
    string discountBondProbePortfolioXml(double notional = 1.0) {
        ostringstream oss;
        oss << R"(
<Portfolio>
  <Trade id="DiscountBond_USD_1Y6M">
    <TradeType>DiscountBondProbe</TradeType>
    <Envelope>
      <CounterParty>CPTY_A</CounterParty>
      <NettingSetId>CPTY_A</NettingSetId>
    </Envelope>
    <DiscountBondProbeData>
      <Currency>USD</Currency>
      <Maturity>2025-09-06</Maturity>
      <Notional>)" << fixed << setprecision(1) << notional << R"(</Notional>
    </DiscountBondProbeData>
  </Trade>
</Portfolio>
)";
        return oss.str();
    }

    // Build multi-probe portfolio: 4 USD + 2 EUR ZCBs at different maturities
    string multiProbePortfolioXml() {
        return R"(
<Portfolio>
  <Trade id="DBP_USD_6M">
    <TradeType>DiscountBondProbe</TradeType>
    <Envelope><CounterParty>CPTY_A</CounterParty><NettingSetId>CPTY_A</NettingSetId></Envelope>
    <DiscountBondProbeData>
      <Currency>USD</Currency>
      <Maturity>2024-09-06</Maturity>
      <Notional>1000000.0</Notional>
    </DiscountBondProbeData>
  </Trade>
  <Trade id="DBP_USD_1Y6M">
    <TradeType>DiscountBondProbe</TradeType>
    <Envelope><CounterParty>CPTY_A</CounterParty><NettingSetId>CPTY_A</NettingSetId></Envelope>
    <DiscountBondProbeData>
      <Currency>USD</Currency>
      <Maturity>2025-09-06</Maturity>
      <Notional>2000000.0</Notional>
    </DiscountBondProbeData>
  </Trade>
  <Trade id="DBP_USD_5Y">
    <TradeType>DiscountBondProbe</TradeType>
    <Envelope><CounterParty>CPTY_A</CounterParty><NettingSetId>CPTY_A</NettingSetId></Envelope>
    <DiscountBondProbeData>
      <Currency>USD</Currency>
      <Maturity>2029-03-06</Maturity>
      <Notional>500000.0</Notional>
    </DiscountBondProbeData>
  </Trade>
  <Trade id="DBP_USD_10Y">
    <TradeType>DiscountBondProbe</TradeType>
    <Envelope><CounterParty>CPTY_A</CounterParty><NettingSetId>CPTY_A</NettingSetId></Envelope>
    <DiscountBondProbeData>
      <Currency>USD</Currency>
      <Maturity>2034-03-06</Maturity>
      <Notional>750000.0</Notional>
    </DiscountBondProbeData>
  </Trade>
  <Trade id="DBP_EUR_1Y6M">
    <TradeType>DiscountBondProbe</TradeType>
    <Envelope><CounterParty>CPTY_A</CounterParty><NettingSetId>CPTY_A</NettingSetId></Envelope>
    <DiscountBondProbeData>
      <Currency>EUR</Currency>
      <Maturity>2025-09-06</Maturity>
      <Notional>1500000.0</Notional>
    </DiscountBondProbeData>
  </Trade>
  <Trade id="DBP_EUR_5Y">
    <TradeType>DiscountBondProbe</TradeType>
    <Envelope><CounterParty>CPTY_A</CounterParty><NettingSetId>CPTY_A</NettingSetId></Envelope>
    <DiscountBondProbeData>
      <Currency>EUR</Currency>
      <Maturity>2029-03-06</Maturity>
      <Notional>400000.0</Notional>
    </DiscountBondProbeData>
  </Trade>
</Portfolio>
)";
    }

    // Parse ORE sensitivity.csv
    struct OreSensitivityRow {
        string tradeId, factor1;
        double shiftSize1, baseNpv, delta, gamma;
    };

    vector<OreSensitivityRow> parseOreSensitivityCsv(const string& path) {
        vector<OreSensitivityRow> rows;
        ifstream file(path);
        if (!file.is_open()) return rows;
        string line;
        while (getline(file, line)) {
            if (line.empty() || line[0] == '#') continue;
            istringstream iss(line);
            string token;
            vector<string> cols;
            while (getline(iss, token, ',')) cols.push_back(token);
            if (cols.size() < 10) continue;
            OreSensitivityRow row;
            row.tradeId = cols[0];
            row.factor1 = cols[2];
            row.shiftSize1 = atof(cols[3].c_str());
            row.baseNpv = atof(cols[7].c_str());
            row.delta = atof(cols[8].c_str());
            row.gamma = atof(cols[9].c_str());
            rows.push_back(row);
        }
        return rows;
    }

    // Parse ORE npv.csv
    struct OreNpvRow {
        string tradeId;
        double npv;      // NPV in npvCurrency
        double npvBase;  // NPV(Base) in baseCurrency
    };

    // Triangular weight for ORE Forward shift scheme.
    // Replicates ShiftScenarioGenerator::applyShift() from shiftscenariogenerator.cpp.
    Real triangularWeight(Time t, Size j, const vector<Time>& tenors) {
        Time t1 = tenors[j];
        if (j == 0) {
            if (t <= t1) return 1.0;
            if (t >= tenors[1]) return 0.0;
            return (tenors[1] - t) / (tenors[1] - t1);
        }
        if (j == tenors.size() - 1) {
            if (t >= t1) return 1.0;
            if (t <= tenors[j-1]) return 0.0;
            return (t - tenors[j-1]) / (t1 - tenors[j-1]);
        }
        if (t < tenors[j-1] || t > tenors[j+1]) return 0.0;
        if (t <= t1) return (t - tenors[j-1]) / (t1 - tenors[j-1]);
        return (tenors[j+1] - t) / (tenors[j+1] - t1);
    }

    vector<OreNpvRow> parseOreNpvCsv(const string& path) {
        vector<OreNpvRow> rows;
        ifstream file(path);
        if (!file.is_open()) return rows;
        string line;
        while (getline(file, line)) {
            if (line.empty() || line[0] == '#') continue;
            istringstream iss(line);
            string token;
            vector<string> cols;
            while (getline(iss, token, ',')) cols.push_back(token);
            if (cols.size() < 8) continue;
            OreNpvRow row;
            row.tradeId = cols[0];
            row.npv = atof(cols[4].c_str());
            row.npvBase = atof(cols[6].c_str());
            rows.push_back(row);
        }
        return rows;
    }
}

BOOST_AUTO_TEST_CASE(testDiscountBondProbeValidation) {
    BOOST_TEST_MESSAGE("Testing DiscountBondProbe: AAD vs FD sensitivity validation...");

    auto config = buildConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found at "
                           << getSampleInputsDir().string());
        return;
    }

    string portfolioXml = discountBondProbePortfolioXml();

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Baseline ORE pricing (no AADC)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: Baseline ORE Pricing (no AADC) ---");

    double baselineNPV = 0.0;
    {
        OREPortfolioParser parser(config);
        parser.parse(portfolioXml);
        parser.build("baseline");

        for (const auto& [tradeId, trade] : parser.trades()) {
            if (trade->instrument()) {
                baselineNPV = AAD_PASSIVE(trade->instrument()->NPV());
                BOOST_TEST_MESSAGE("  NPV(" << tradeId << ") = "
                                   << fixed << setprecision(10) << baselineNPV);
            }
        }
    }
    BOOST_TEST_MESSAGE("  Expected: DF(2025-09-06) ≈ 0.93 for USD-SOFR curve");
    BOOST_CHECK(baselineNPV > 0.80 && baselineNPV < 1.00);

    // ═══════════════════════════════════════════════════════════════
    // Step 2: AADC recording + per-trade AD sensitivities
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: AADC Recording + AD Sensitivities ---");

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());
    BOOST_TEST_MESSAGE("  Loaded " << tradeIds.size() << " trades");

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    BOOST_REQUIRE(allTradeIds.size() == 1);
    double aadcNPV = prices[0];
    BOOST_TEST_MESSAGE("  AADC NPV = " << fixed << setprecision(10) << aadcNPV);
    BOOST_CHECK_CLOSE(aadcNPV, baselineNPV, 1e-8); // Should match exactly

    // Print per-trade sensitivities
    auto sensiIds = worker.getAllSensitivityIds();
    auto tradeSensiValues = worker.getTradeSensitivityValues(allTradeIds[0]);

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  === Per-Trade AD Sensitivities ===");
    int nonZeroCount = 0;
    vector<pair<string, double>> nonZeroSensis;
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        string name = worker.getSensitivityName(sensiIds[i]);
        double val = tradeSensiValues[i];
        if (abs(val) > 1e-12) {
            nonZeroCount++;
            nonZeroSensis.push_back({name, val});
            BOOST_TEST_MESSAGE("    [" << setw(3) << i << "] "
                               << setw(16) << scientific << setprecision(8) << val
                               << "  " << name);
        }
    }
    BOOST_TEST_MESSAGE("  Total sensitivities: " << sensiIds.size()
                       << ", non-zero: " << nonZeroCount);

    // For a pure discount bond with DF-level inputs, we expect exactly 1
    // non-zero DF sensitivity (the DF at the maturity date, dNPV/dDF = notional)
    // and ZERO swaption vol or FX sensitivities
    int dfSensiCount = 0;
    int volSensiCount = 0;
    for (const auto& [name, val] : nonZeroSensis) {
        // DF-level inputs: names like Discount/USD/45906, Yield/USD/USD-SOFR/45906,
        // IndexCurve/USD-SOFR/45906, etc.
        if (name.find("Discount/") == 0 || name.find("IndexCurve/") == 0 ||
            name.find("Yield/") == 0 || name.find("SwapDiscount/") == 0) dfSensiCount++;
        if (name.find("SWAPTION/") == 0) volSensiCount++;
    }
    BOOST_TEST_MESSAGE("  DF sensitivities: " << dfSensiCount << " (expected 1)");
    BOOST_TEST_MESSAGE("  Vol sensitivities: " << volSensiCount << " (expected 0)");
    BOOST_CHECK_EQUAL(dfSensiCount, 1);
    BOOST_CHECK_EQUAL(volSensiCount, 0);

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Kernel-level FD validation
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Kernel-Level FD Validation ---");

    auto kernel = worker.getKernel(0);
    BOOST_REQUIRE(kernel);

    size_t nInputs = kernel->market_inputs.size();
    size_t nOutputs = kernel->trade_outputs.size();
    BOOST_REQUIRE_EQUAL(nOutputs, 1);

    // Get AD sensitivities at kernel level
    for (size_t j = 0; j < nInputs; ++j) {
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];
    }
    kernel->runForward();

    vector<double> seeds(nOutputs, 0.0);
    seeds[0] = 1.0;
    kernel->runReverse(seeds);

    vector<double> adSensi(nInputs);
    for (size_t i = 0; i < nInputs; ++i) {
        adSensi[i] = kernel->getSensitivity(i);
    }

    // Print non-zero kernel-level sensitivities
    BOOST_TEST_MESSAGE("  Kernel inputs: " << nInputs);
    int kernelNonZero = 0;
    for (size_t i = 0; i < nInputs; ++i) {
        if (abs(adSensi[i]) > 1e-12) {
            kernelNonZero++;
            BOOST_TEST_MESSAGE("    [" << setw(3) << i << "] "
                               << setw(16) << scientific << setprecision(8) << adSensi[i]
                               << "  " << kernel->market_inputs[i].first);
        }
    }
    BOOST_TEST_MESSAGE("  Non-zero kernel sensitivities: " << kernelNonZero);

    // FD validation for each non-zero sensitivity
    double h = 1e-7; // small bump for pure interpolation (no calibration noise)
    int fdChecked = 0, fdPassed = 0;
    double worstRelErr = 0.0;
    string worstInput;

    for (size_t i = 0; i < nInputs; ++i) {
        if (abs(adSensi[i]) < 1e-12) continue;

        double baseVal = kernel->recording_market_input_values[i];

        // Bump up
        for (size_t j = 0; j < nInputs; ++j)
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal + h;
        auto upResults = kernel->runForward();

        // Bump down
        for (size_t j = 0; j < nInputs; ++j)
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal - h;
        auto downResults = kernel->runForward();

        double fdSensi = (upResults[0] - downResults[0]) / (2.0 * h);
        double relErr = (abs(fdSensi) > 1e-15)
            ? abs(adSensi[i] - fdSensi) / abs(fdSensi)
            : abs(adSensi[i] - fdSensi);

        fdChecked++;
        bool pass = relErr < 1e-4; // Very tight tolerance — pure interpolation
        if (pass) fdPassed++;

        if (relErr > worstRelErr) {
            worstRelErr = relErr;
            worstInput = kernel->market_inputs[i].first;
        }

        BOOST_TEST_MESSAGE("    " << kernel->market_inputs[i].first
                           << "  AD=" << scientific << setprecision(10) << adSensi[i]
                           << "  FD=" << fdSensi
                           << "  relErr=" << fixed << setprecision(2) << relErr * 100.0 << "%"
                           << (pass ? "" : "  *** FAIL"));
    }

    // Reset kernel
    for (size_t j = 0; j < nInputs; ++j)
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Kernel FD: " << fdPassed << "/" << fdChecked
                       << " pass (<0.01% relErr)");
    BOOST_TEST_MESSAGE("  Worst relErr: " << scientific << setprecision(2) << worstRelErr
                       << " (" << worstInput << ")");
    BOOST_CHECK(fdChecked > 0);
    BOOST_CHECK_EQUAL(fdPassed, fdChecked);

    // ═══════════════════════════════════════════════════════════════
    // Step 4: Sensitivity name summary
    //
    // With DF-level inputs, E2E FD via SimpleQuote bumping is not applicable
    // (inputs are DF values at discount() call sites, not loader quotes).
    // Kernel-level FD (Step 3) validates correctness.
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: Sensitivity Name Summary ---");

    BOOST_TEST_MESSAGE("  Worker-level vs Kernel-level sensitivity names:");
    for (size_t i = 0; i < nInputs; ++i) {
        if (abs(adSensi[i]) > 1e-12) {
            BOOST_TEST_MESSAGE("    Kernel[" << i << "]: " << kernel->market_inputs[i].first
                               << "  AD=" << scientific << setprecision(8) << adSensi[i]);
        }
    }
    for (const auto& [name, val] : nonZeroSensis) {
        BOOST_TEST_MESSAGE("    Worker: " << name
                           << "  AD=" << scientific << setprecision(8) << val);
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 5: Analytical validation of sensitivity values
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 5: Analytical Validation ---");

    // With DF-level inputs: NPV = DF(T) * notional
    // So dNPV/dDF = notional = 1.0 (unit notional in this test)
    // There should be exactly 1 non-zero sensitivity.

    if (nonZeroSensis.size() == 1) {
        double dfSensi = nonZeroSensis[0].second;
        double expectedSensi = 1.0; // dNPV/dDF = notional = 1.0
        BOOST_TEST_MESSAGE("  dNPV/dDF = " << scientific << setprecision(8) << dfSensi);
        BOOST_TEST_MESSAGE("  Expected = " << expectedSensi << " (notional)");

        // Check positive (increasing DF → higher NPV)
        BOOST_CHECK_MESSAGE(dfSensi > 0.0,
            "Sensitivity to DF should be positive, got " << dfSensi);

        // Check dNPV/dDF ≈ notional (should be exact)
        double relErr = abs(dfSensi - expectedSensi) / abs(expectedSensi);
        BOOST_TEST_MESSAGE("  dNPV/dDF relErr: " << fixed << setprecision(6) << relErr * 100.0 << "%");
        BOOST_CHECK(relErr < 1e-4); // 0.01% — should be very close
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Summary ===");
    BOOST_TEST_MESSAGE("  NPV: " << fixed << setprecision(10) << aadcNPV
                       << " (baseline: " << baselineNPV << ")");
    BOOST_TEST_MESSAGE("  Non-zero AAD sensitivities: " << nonZeroCount
                       << " (IR: " << dfSensiCount << ", Vol: " << volSensiCount << ")");
    BOOST_TEST_MESSAGE("  Kernel FD: " << fdPassed << "/" << fdChecked << " pass");
}

BOOST_AUTO_TEST_CASE(testMultiProbeNameConsistency) {
    BOOST_TEST_MESSAGE("Testing sensitivity name consistency: worker-level vs kernel-level...");

    auto config = buildConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    // Use multi-probe portfolio (4 USD + 2 EUR, fast — no LGM calibration)
    string portfolioXml = multiProbePortfolioXml();

    BOOST_TEST_MESSAGE("  Portfolio: 6 DiscountBondProbe trades (4 USD + 2 EUR)");

    // ═══════════════════════════════════════════════════════════════
    // Step 1: AADC recording + calculate with trade-level risk
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: AADC Recording + Trade-Level Risk ---");

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());
    BOOST_TEST_MESSAGE("  Loaded " << tradeIds.size() << " trades");

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    BOOST_TEST_MESSAGE("  Trade count: " << allTradeIds.size());
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        string tid = worker.getTradeStringId(allTradeIds[i]);
        BOOST_TEST_MESSAGE("  NPV(" << tid << ") = " << fixed << setprecision(2) << prices[i] << " USD");
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 2: Name consistency check
    //   getAllSensitivityIds() should be sorted, matching the order
    //   used by getTradeSensitivityValues/getScopeSensitivityValues
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: Name Consistency Check ---");

    auto sensiIds = worker.getAllSensitivityIds();
    BOOST_TEST_MESSAGE("  Total sensitivities: " << sensiIds.size());

    // Verify getAllSensitivityIds is sorted
    bool isSorted = true;
    for (size_t i = 1; i < sensiIds.size(); ++i) {
        if (sensiIds[i].value <= sensiIds[i-1].value) {
            isSorted = false;
            BOOST_TEST_MESSAGE("  ERROR: sensiIds not sorted at index " << i
                               << ": " << sensiIds[i-1].value << " >= " << sensiIds[i].value);
            break;
        }
    }
    BOOST_CHECK_MESSAGE(isSorted, "getAllSensitivityIds() must return sorted IDs");

    // For each trade, verify getSensitivityIdsForTrade returns a subset of getAllSensitivityIds
    // and that getTradeSensitivityValues is aligned with the trade's sensi IDs
    for (auto tid : allTradeIds) {
        auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
        auto tradeSensiValues = worker.getTradeSensitivityValues(tid);
        BOOST_REQUIRE_EQUAL(tradeSensiIds.size(), tradeSensiValues.size());

        // tradeSensiIds should also be sorted (comes from std::set)
        for (size_t i = 1; i < tradeSensiIds.size(); ++i) {
            BOOST_CHECK(tradeSensiIds[i].value > tradeSensiIds[i-1].value);
        }
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Kernel-to-worker name mapping check
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Kernel-to-Worker Name Mapping ---");

    auto kernel = worker.getKernel(0);
    BOOST_REQUIRE(kernel);

    size_t nInputs = kernel->market_inputs.size();
    size_t nOutputs = kernel->trade_outputs.size();
    BOOST_TEST_MESSAGE("  Kernel inputs: " << nInputs << ", outputs: " << nOutputs);

    // Find DBP_USD_1Y6M output index in kernel
    size_t targetOutputIdx = nOutputs; // sentinel
    for (size_t j = 0; j < nOutputs; ++j) {
        if (kernel->trade_outputs[j].first == "DBP_USD_1Y6M") {
            targetOutputIdx = j;
            break;
        }
    }
    BOOST_REQUIRE_MESSAGE(targetOutputIdx < nOutputs, "DBP_USD_1Y6M not found in kernel outputs");
    BOOST_TEST_MESSAGE("  Target trade (DBP_USD_1Y6M) is kernel output index " << targetOutputIdx);

    // Get AD sensitivities for DFStrip only
    for (size_t j = 0; j < nInputs; ++j)
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];
    kernel->runForward();
    vector<double> seeds(nOutputs, 0.0);
    seeds[targetOutputIdx] = 1.0;
    kernel->runReverse(seeds);

    vector<double> adSensi(nInputs);
    for (size_t i = 0; i < nInputs; ++i)
        adSensi[i] = kernel->getSensitivity(i);

    // Find DBP_USD_1Y6M trade ID in worker
    aadc_liverisk::TradeId targetTradeId;
    for (auto tid : allTradeIds) {
        if (worker.getTradeStringId(tid) == "DBP_USD_1Y6M") {
            targetTradeId = tid;
            break;
        }
    }
    BOOST_REQUIRE_MESSAGE(targetTradeId != aadc_liverisk::TradeId(), "DBP_USD_1Y6M not found in worker");
    auto targetSensiIds = worker.getSensitivityIdsForTrade(targetTradeId);
    auto targetSensiValues = worker.getTradeSensitivityValues(targetTradeId);
    map<string, double> workerNameToValue;
    for (size_t i = 0; i < targetSensiIds.size(); ++i) {
        string name = worker.getSensitivityName(targetSensiIds[i]);
        workerNameToValue[name] = targetSensiValues[i];
    }

    // Check: for each kernel input with non-zero AD (from DFStrip seed),
    // verify the name exists in worker and the value matches
    int nameMatches = 0, nameMismatches = 0;
    int valueMatches = 0, valueMismatches = 0;
    for (size_t i = 0; i < nInputs; ++i) {
        if (abs(adSensi[i]) < 1e-12) continue;

        const string& kernelName = kernel->market_inputs[i].first;
        auto it = workerNameToValue.find(kernelName);
        if (it != workerNameToValue.end()) {
            nameMatches++;
            double workerVal = it->second;
            double relErr = (abs(adSensi[i]) > 1e-12)
                ? abs(adSensi[i] - workerVal) / abs(adSensi[i]) : abs(workerVal);
            if (relErr < 1e-6) {
                valueMatches++;
            } else {
                valueMismatches++;
                BOOST_TEST_MESSAGE("    VALUE MISMATCH: " << kernelName
                                   << "  kernel=" << scientific << setprecision(6) << adSensi[i]
                                   << "  worker=" << workerVal
                                   << "  relErr=" << fixed << setprecision(4) << relErr);
            }
        } else {
            nameMismatches++;
            BOOST_TEST_MESSAGE("    NAME MISMATCH: kernel[" << i << "] = " << kernelName
                               << "  (not found in worker)");
        }
    }

    int totalNonZero = nameMatches + nameMismatches;
    BOOST_TEST_MESSAGE("  Target trade non-zero kernel sensitivities: " << totalNonZero);
    BOOST_TEST_MESSAGE("  Name matches: " << nameMatches << ", mismatches: " << nameMismatches);
    BOOST_TEST_MESSAGE("  Value matches: " << valueMatches << ", mismatches: " << valueMismatches);
    BOOST_CHECK_EQUAL(nameMismatches, 0);
    BOOST_CHECK_EQUAL(valueMismatches, 0);

    // ═══════════════════════════════════════════════════════════════
    // Step 4: FD spot-check on 10 largest sensitivities
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: FD Spot-Check (10 Largest) ---");

    // Collect all non-zero sensitivities and sort by magnitude
    vector<pair<size_t, double>> nonZeroInputs;
    for (size_t i = 0; i < nInputs; ++i) {
        if (abs(adSensi[i]) > 1e-6)
            nonZeroInputs.push_back({i, adSensi[i]});
    }
    sort(nonZeroInputs.begin(), nonZeroInputs.end(),
         [](const auto& a, const auto& b) { return abs(a.second) > abs(b.second); });

    int fdChecked = 0, fdPassed = 0;
    double h = 1e-7;

    for (size_t idx = 0; idx < min(nonZeroInputs.size(), size_t(10)); ++idx) {
        size_t i = nonZeroInputs[idx].first;
        double baseVal = kernel->recording_market_input_values[i];

        // Bump up
        for (size_t j = 0; j < nInputs; ++j)
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal + h;
        auto upResults = kernel->runForward();

        // Bump down
        for (size_t j = 0; j < nInputs; ++j)
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        kernel->ws->valp(kernel->market_inputs[i].second)[0] = baseVal - h;
        auto downResults = kernel->runForward();

        double fdSensi = (upResults[targetOutputIdx] - downResults[targetOutputIdx]) / (2.0 * h);
        double relErr = (abs(fdSensi) > 1e-15)
            ? abs(adSensi[i] - fdSensi) / abs(fdSensi)
            : abs(adSensi[i] - fdSensi);

        fdChecked++;
        bool pass = relErr < 0.001; // 0.1%
        if (pass) fdPassed++;

        BOOST_TEST_MESSAGE("    " << kernel->market_inputs[i].first
                           << "  AD=" << scientific << setprecision(6) << adSensi[i]
                           << "  FD=" << fdSensi
                           << "  relErr=" << fixed << setprecision(4) << relErr * 100.0 << "%"
                           << (pass ? "" : "  *** FAIL"));
    }

    // Reset kernel
    for (size_t j = 0; j < nInputs; ++j)
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  FD spot-check: " << fdPassed << "/" << fdChecked << " pass");
    BOOST_CHECK(fdChecked > 0);
    BOOST_CHECK_EQUAL(fdPassed, fdChecked);

    // ═══════════════════════════════════════════════════════════════
    // Summary
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Summary ===");
    BOOST_TEST_MESSAGE("  Trades: " << allTradeIds.size());
    BOOST_TEST_MESSAGE("  Sensitivities: " << sensiIds.size());
    BOOST_TEST_MESSAGE("  getAllSensitivityIds() sorted: " << (isSorted ? "YES" : "NO"));
    BOOST_TEST_MESSAGE("  Name consistency: " << nameMatches << "/" << totalNonZero << " match");
    BOOST_TEST_MESSAGE("  FD spot-check: " << fdPassed << "/" << fdChecked << " pass");
}

BOOST_AUTO_TEST_CASE(testOREvsAADComparison) {
    BOOST_TEST_MESSAGE("Testing ORE sensitivity vs AADC AAD sensitivity comparison...");

    auto config = buildConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Read pre-generated ORE output
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: Read ORE Output ---");

    auto oreOutputDir = getSampleInputsDir() / "Output_DBP";
    string sensiCsvPath = (oreOutputDir / "sensitivity.csv").string();
    string npvCsvPath = (oreOutputDir / "npv.csv").string();

    if (!boost::filesystem::exists(sensiCsvPath)) {
        BOOST_TEST_MESSAGE("Skipping test - ORE output not found at " << sensiCsvPath);
        BOOST_TEST_MESSAGE("Run: python testdata/run_tests.py --ore-native <ore> first to generate ORE output.");
        return;
    }

    // Parse ORE NPV
    auto npvRows = parseOreNpvCsv(npvCsvPath);
    double oreNpv = 0.0;
    for (const auto& row : npvRows) {
        if (row.tradeId == "DiscountBond_USD_1Y6M") {
            oreNpv = row.npv;
            break;
        }
    }
    BOOST_REQUIRE_MESSAGE(oreNpv > 0.0, "DiscountBond_USD_1Y6M not found in ORE npv.csv");
    BOOST_TEST_MESSAGE("  ORE NPV = " << fixed << setprecision(2) << oreNpv);

    // Parse ORE sensitivities — filter for DiscountCurve/USD
    auto sensiRows = parseOreSensitivityCsv(sensiCsvPath);
    double oreTotalDv01 = 0.0;
    double oreBaseNpv = 0.0;
    vector<pair<string, double>> oreDeltas; // factor → delta
    for (const auto& row : sensiRows) {
        if (row.tradeId == "DiscountBond_USD_1Y6M" &&
            row.factor1.find("DiscountCurve/USD/") == 0 &&
            abs(row.delta) > 1e-6) {
            oreDeltas.push_back({row.factor1, row.delta});
            oreTotalDv01 += row.delta;
            oreBaseNpv = row.baseNpv;
        }
    }
    BOOST_REQUIRE_MESSAGE(!oreDeltas.empty(), "No DiscountCurve/USD deltas found in sensitivity.csv");
    BOOST_TEST_MESSAGE("  ORE Base NPV (SimMarket) = " << fixed << setprecision(2) << oreBaseNpv);
    BOOST_TEST_MESSAGE("  ORE DiscountCurve/USD deltas:");
    for (const auto& [factor, delta] : oreDeltas) {
        BOOST_TEST_MESSAGE("    " << factor << " = " << fixed << setprecision(2) << delta);
    }
    BOOST_TEST_MESSAGE("  ORE total DV01 = " << fixed << setprecision(4) << oreTotalDv01);

    // ═══════════════════════════════════════════════════════════════
    // Step 2: Run AADC worker with $1M notional
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: AADC Worker ---");

    string portfolioXml = discountBondProbePortfolioXml(1000000.0);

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
    BOOST_REQUIRE(allTradeIds.size() == 1);
    double aadcNpv = prices[0];
    BOOST_TEST_MESSAGE("  AADC NPV = " << fixed << setprecision(2) << aadcNpv);

    // Compute AAD total DV01 from DF-level sensitivities.
    // With DF-level inputs: dNPV/dDF is what AAD gives.
    // DV01 = sum_i( dNPV/dDF_i * dDF_i/dr * shift )
    //      = sum_i( dNPV/dDF_i * (-T_i * DF_i) * 0.0001 )
    // For a single ZCB: DV01 = notional * (-T * DF) * 0.0001
    auto sensiIds = worker.getAllSensitivityIds();
    auto tradeSensiValues = worker.getTradeSensitivityValues(allTradeIds[0]);

    // Get kernel to access DF values and times
    auto kernel = worker.getKernel(0);
    BOOST_REQUIRE(kernel);

    double aadcTotalDv01 = 0.0;
    vector<pair<string, double>> aadcSensis; // name → dNPV/dDF
    for (size_t i = 0; i < sensiIds.size(); ++i) {
        string name = worker.getSensitivityName(sensiIds[i]);
        double dNPV_dDF = tradeSensiValues[i];
        if ((name.find("Discount/") == 0 || name.find("IndexCurve/") == 0 ||
             name.find("Yield/") == 0 || name.find("SwapDiscount/") == 0) && abs(dNPV_dDF) > 1e-12) {
            aadcSensis.push_back({name, dNPV_dDF});

            // Find this input in the kernel to get DF value and time
            for (size_t j = 0; j < kernel->market_inputs.size(); ++j) {
                if (kernel->market_inputs[j].first == name) {
                    double dfVal = kernel->recording_market_input_values[j];
                    double t = kernel->recording_market_input_times[j];
                    // DV01 = dNPV/dDF * dDF/dr * shift = dNPV/dDF * (-t * DF) * 0.0001
                    aadcTotalDv01 += dNPV_dDF * (-t * dfVal) * 0.0001;
                    break;
                }
            }
        }
    }

    BOOST_TEST_MESSAGE("  AADC DF sensitivities (Discount/USD/...):");
    for (const auto& [name, val] : aadcSensis) {
        BOOST_TEST_MESSAGE("    " << name << "  dNPV/dDF=" << scientific << setprecision(6) << val);
    }
    BOOST_TEST_MESSAGE("  AADC total DV01 = " << fixed << setprecision(4) << aadcTotalDv01);

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Analytical DV01
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Analytical DV01 ---");

    // For ZCB: total DV01 = -DF(T) * T * notional * shift_size
    // DF ≈ aadcNpv / notional, T ≈ 1.50 years
    double df = aadcNpv / 1000000.0;
    double T = 1.5; // approximate
    double analyticalDv01 = -df * T * 1000000.0 * 0.0001;
    BOOST_TEST_MESSAGE("  DF = " << fixed << setprecision(6) << df);
    BOOST_TEST_MESSAGE("  T ≈ " << T << " years");
    BOOST_TEST_MESSAGE("  Analytical DV01 = -DF*T*N*h = " << fixed << setprecision(4) << analyticalDv01);

    // ═══════════════════════════════════════════════════════════════
    // Step 4: Comparisons
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: Comparisons ---");

    // NPV: ORE TodaysMarket NPV vs AADC NPV (should be exact)
    double npvRelErr = abs(oreNpv - aadcNpv) / abs(oreNpv) * 100.0;
    BOOST_TEST_MESSAGE("  NPV: ORE=" << fixed << setprecision(2) << oreNpv
                       << "  AADC=" << aadcNpv
                       << "  relErr=" << setprecision(6) << npvRelErr << "%");
    BOOST_CHECK_CLOSE(oreNpv, aadcNpv, 0.001); // 0.001% tolerance

    // Total DV01: ORE vs AADC (model-independent for ZCB)
    double dv01RelErr = abs(oreTotalDv01 - aadcTotalDv01) / abs(oreTotalDv01) * 100.0;
    BOOST_TEST_MESSAGE("  DV01: ORE=" << fixed << setprecision(4) << oreTotalDv01
                       << "  AADC=" << aadcTotalDv01
                       << "  relErr=" << setprecision(2) << dv01RelErr << "%");
    BOOST_CHECK_CLOSE(oreTotalDv01, aadcTotalDv01, 0.01); // 0.01% tolerance

    // Both vs analytical
    double oreVsAnalytical = abs(oreTotalDv01 - analyticalDv01) / abs(analyticalDv01) * 100.0;
    double aadcVsAnalytical = abs(aadcTotalDv01 - analyticalDv01) / abs(analyticalDv01) * 100.0;
    BOOST_TEST_MESSAGE("  Analytical DV01 = " << fixed << setprecision(4) << analyticalDv01);
    BOOST_TEST_MESSAGE("  ORE vs analytical: " << setprecision(2) << oreVsAnalytical << "%");
    BOOST_TEST_MESSAGE("  AADC vs analytical: " << aadcVsAnalytical << "%");

    // ═══════════════════════════════════════════════════════════════
    // Summary
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Summary ===");
    BOOST_TEST_MESSAGE("  ORE NPV:  " << fixed << setprecision(2) << oreNpv << " USD");
    BOOST_TEST_MESSAGE("  AADC NPV: " << aadcNpv << " USD  (diff=" << setprecision(6) << npvRelErr << "%)");
    BOOST_TEST_MESSAGE("  ORE  total DV01: " << setprecision(4) << oreTotalDv01);
    BOOST_TEST_MESSAGE("  AADC total DV01: " << aadcTotalDv01);
    BOOST_TEST_MESSAGE("  Analytical DV01: " << analyticalDv01);
    BOOST_TEST_MESSAGE("  DV01 ORE vs AADC: " << setprecision(2) << dv01RelErr << "%");
}

BOOST_AUTO_TEST_CASE(testDFToOREBucketMapping) {
    BOOST_TEST_MESSAGE("Testing AADC daily DF sensitivity → ORE bucketed sensitivity mapping...");

    auto config = buildConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    // Check ORE output exists
    auto inputDir = getSampleInputsDir() / "Input";
    auto oreOutputDir = getSampleInputsDir() / "Output_DBP";
    string sensiCsvPath = (oreOutputDir / "sensitivity.csv").string();
    if (!boost::filesystem::exists(sensiCsvPath)) {
        BOOST_TEST_MESSAGE("Skipping test - ORE output not found at " << sensiCsvPath);
        BOOST_TEST_MESSAGE("Run: python testdata/run_tests.py --ore-native <ore> first.");
        return;
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Load ORE sensitivity config
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: Load ORE Sensitivity Config ---");

    auto sensiData = QuantLib::ext::make_shared<ore::analytics::SensitivityScenarioData>();
    sensiData->fromFile((inputDir / "sensitivity.xml").string());

    auto usdShiftIt = sensiData->discountCurveShiftData().find("USD");
    BOOST_REQUIRE_MESSAGE(usdShiftIt != sensiData->discountCurveShiftData().end(),
                          "No DiscountCurve shift data for USD in sensitivity.xml");
    auto usdShift = usdShiftIt->second;

    BOOST_TEST_MESSAGE("  Shift type: " << (usdShift->shiftType == ore::analytics::ShiftType::Absolute ? "Absolute" : "Relative"));
    BOOST_TEST_MESSAGE("  Shift size: " << usdShift->shiftSize);
    BOOST_TEST_MESSAGE("  Shift tenors: " << usdShift->shiftTenors.size());
    for (Size i = 0; i < usdShift->shiftTenors.size(); i++)
        BOOST_TEST_MESSAGE("    [" << i << "] " << usdShift->shiftTenors[i]);

    // ═══════════════════════════════════════════════════════════════
    // Step 2: Build shift (spread) curves — level-independent
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: Build Shift Curves ---");

    DayCounter dc = Actual365Fixed();
    Date asof = Settings::instance().evaluationDate();
    BOOST_TEST_MESSAGE("  Asof: " << asof);

    // Convert shift tenors to times (with t=0 anchor)
    vector<Time> smTimes = {0.0};
    for (auto& tenor : usdShift->shiftTenors)
        smTimes.push_back(dc.yearFraction(asof, asof + tenor));

    vector<Time> shiftTimes(smTimes.begin() + 1, smTimes.end());
    Real h = usdShift->shiftSize;

    // Build one shift curve per bucket
    vector<QuantLib::ext::shared_ptr<YieldTermStructure>> shiftCurves;
    for (Size j = 0; j < shiftTimes.size(); j++) {
        vector<Handle<Quote>> spreadQuotes;
        spreadQuotes.push_back(Handle<Quote>(QuantLib::ext::make_shared<SimpleQuote>(1.0)));  // t=0
        for (Size k = 0; k < shiftTimes.size(); k++) {
            Real w = triangularWeight(shiftTimes[k], j, shiftTimes);
            Real spreadDF = std::exp(-w * h * shiftTimes[k]);
            spreadQuotes.push_back(Handle<Quote>(QuantLib::ext::make_shared<SimpleQuote>(spreadDF)));
        }
        auto curve = QuantLib::ext::make_shared<QuantExt::InterpolatedDiscountCurve2>(
            smTimes, spreadQuotes, dc,
            QuantExt::InterpolatedDiscountCurve2::Interpolation::logLinear,
            QuantExt::InterpolatedDiscountCurve2::Extrapolation::flatFwd);
        shiftCurves.push_back(curve);
    }
    BOOST_TEST_MESSAGE("  Built " << shiftCurves.size() << " shift curves");

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Run AADC worker on DiscountBondProbe ($1M)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: AADC Worker ---");

    string portfolioXml = discountBondProbePortfolioXml(1000000.0);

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
    BOOST_REQUIRE(allTradeIds.size() == 1);
    double aadcNpv = prices[0];
    BOOST_TEST_MESSAGE("  AADC NPV = " << fixed << setprecision(2) << aadcNpv);

    // ═══════════════════════════════════════════════════════════════
    // Step 4: Collect daily DF sensitivities + base DFs from kernel
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: Collect AADC DF Sensitivities ---");

    auto sensiIds = worker.getAllSensitivityIds();
    auto tradeSensiValues = worker.getTradeSensitivityValues(allTradeIds[0]);
    auto marketData = worker.getMarketData();        // zero rates
    auto marketTimes = worker.getMarketInputTimes();  // times
    auto marketTypes = worker.getMarketInputTypes();

    // Build name→index lookup for market inputs
    auto marketInputIds = worker.getMarketInputIds();
    map<string, size_t> marketNameToIdx;
    for (size_t i = 0; i < marketInputIds.size(); i++)
        marketNameToIdx[worker.getMarketInputName(marketInputIds[i])] = i;

    // Collect USD discount curve sensitivities
    struct DFSensi {
        Date date;
        Real dNPV_dDF;
        Real baseDF;
        string name;
    };
    vector<DFSensi> usdSensis;

    for (size_t i = 0; i < sensiIds.size(); i++) {
        if (abs(tradeSensiValues[i]) < 1e-12) continue;
        string name = worker.getSensitivityName(sensiIds[i]);
        // Filter for USD yield/discount curve
        if (name.find("Yield/USD/") != 0 && name.find("Discount/USD/") != 0 &&
            name.find("IndexCurve/USD") != 0 && name.find("SwapDiscount/USD") != 0)
            continue;

        // Parse serial date from name
        size_t lastSlash = name.rfind('/');
        if (lastSlash == string::npos) continue;
        long serial = atol(name.substr(lastSlash + 1).c_str());
        if (serial <= 0) continue;

        // Find base DF from kernel inputs
        auto it = marketNameToIdx.find(name);
        if (it == marketNameToIdx.end()) {
            BOOST_TEST_MESSAGE("  WARNING: sensitivity " << name << " not found in market inputs");
            continue;
        }
        size_t idx = it->second;
        Real baseDF = (marketTypes[idx] == aadc_liverisk::MarketInputType::DiscountFactor)
                          ? std::exp(-marketData[idx] * marketTimes[idx])
                          : marketData[idx];

        usdSensis.push_back({Date(serial), tradeSensiValues[i], baseDF, name});
        BOOST_TEST_MESSAGE("  " << name << "  dNPV/dDF=" << scientific << setprecision(6) << tradeSensiValues[i]
                           << "  baseDF=" << fixed << setprecision(8) << baseDF
                           << "  date=" << Date(serial));
    }
    BOOST_TEST_MESSAGE("  USD DF sensitivities: " << usdSensis.size());

    // ═══════════════════════════════════════════════════════════════
    // Step 5: Map to ORE buckets
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 5: Map AADC → ORE Buckets ---");

    vector<Real> mappedDeltas(shiftTimes.size(), 0.0);
    for (Size j = 0; j < shiftTimes.size(); j++) {
        for (const auto& s : usdSensis) {
            Real spreadFactor = shiftCurves[j]->discount(s.date);
            mappedDeltas[j] += s.dNPV_dDF * s.baseDF * (spreadFactor - 1.0);
        }
    }

    BOOST_TEST_MESSAGE("  Mapped AADC deltas:");
    Real mappedTotal = 0.0;
    for (Size j = 0; j < shiftTimes.size(); j++) {
        if (abs(mappedDeltas[j]) > 1e-6) {
            BOOST_TEST_MESSAGE("    [" << j << "] " << usdShift->shiftTenors[j]
                               << "  delta=" << fixed << setprecision(4) << mappedDeltas[j]);
        }
        mappedTotal += mappedDeltas[j];
    }
    BOOST_TEST_MESSAGE("  Mapped total DV01 = " << fixed << setprecision(4) << mappedTotal);

    // ═══════════════════════════════════════════════════════════════
    // Step 6: Compare with ORE CSV
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 6: Compare with ORE ---");

    auto sensiRows = parseOreSensitivityCsv(sensiCsvPath);

    // Build ORE deltas by bucket index
    // ORE factor format: DiscountCurve/USD/<index>/<tenor>
    map<Size, pair<string, Real>> oreDeltas; // index → (factor, delta)
    Real oreTotal = 0.0;
    for (const auto& row : sensiRows) {
        if (row.tradeId != "DiscountBond_USD_1Y6M") continue;
        if (row.factor1.find("DiscountCurve/USD/") != 0) continue;
        if (abs(row.delta) < 1e-8) continue;

        // Parse bucket index from DiscountCurve/USD/<index>/<tenor>
        string rest = row.factor1.substr(string("DiscountCurve/USD/").size());
        Size bucketIdx = atoi(rest.c_str());
        oreDeltas[bucketIdx] = {row.factor1, row.delta};
        oreTotal += row.delta;
    }

    BOOST_TEST_MESSAGE("  ORE deltas:");
    for (const auto& [idx, p] : oreDeltas) {
        BOOST_TEST_MESSAGE("    [" << idx << "] " << p.first << "  delta=" << fixed << setprecision(4) << p.second);
    }
    BOOST_TEST_MESSAGE("  ORE total DV01 = " << fixed << setprecision(4) << oreTotal);

    // Compare per-bucket
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  === Per-Bucket Comparison ===");
    int compared = 0, matched = 0;
    for (const auto& [idx, p] : oreDeltas) {
        if (idx >= shiftTimes.size()) continue;
        Real oreDelta = p.second;
        Real mappedDelta = mappedDeltas[idx];
        Real relErr = (abs(oreDelta) > 1e-8) ? abs(mappedDelta - oreDelta) / abs(oreDelta) : abs(mappedDelta);

        compared++;
        bool pass = relErr < 1e-4;  // 0.01% tolerance
        if (pass) matched++;

        BOOST_TEST_MESSAGE("    " << p.first
                           << "  ORE=" << fixed << setprecision(4) << oreDelta
                           << "  AADC=" << mappedDelta
                           << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                           << (pass ? "" : "  *** FAIL"));
        BOOST_CHECK_MESSAGE(pass, "Bucket " << p.first << " relErr=" << relErr * 100.0 << "% > 0.01%");
    }

    // Compare totals
    Real totalRelErr = abs(mappedTotal - oreTotal) / abs(oreTotal);
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Total DV01: ORE=" << fixed << setprecision(4) << oreTotal
                       << "  AADC=" << mappedTotal
                       << "  relErr=" << setprecision(4) << totalRelErr * 100.0 << "%");
    BOOST_CHECK_MESSAGE(totalRelErr < 1e-4, "Total DV01 relErr=" << totalRelErr * 100.0 << "% > 0.01%");

    // ═══════════════════════════════════════════════════════════════
    // Summary
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Summary ===");
    BOOST_TEST_MESSAGE("  AADC NPV: " << fixed << setprecision(2) << aadcNpv);
    BOOST_TEST_MESSAGE("  DF sensitivities: " << usdSensis.size());
    BOOST_TEST_MESSAGE("  Shift buckets: " << shiftTimes.size());
    BOOST_TEST_MESSAGE("  Per-bucket match: " << matched << "/" << compared);
    BOOST_TEST_MESSAGE("  Total DV01 relErr: " << setprecision(4) << totalRelErr * 100.0 << "%");
}

BOOST_AUTO_TEST_CASE(testMultiProbeOREBucketMapping) {
    BOOST_TEST_MESSAGE("Testing AADC DF→ORE bucket mapping for multi-currency portfolio (USD+EUR, trade + scope + FX)...");

    auto config = buildConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    auto inputDir = getSampleInputsDir() / "Input";
    auto oreOutputDir = getSampleInputsDir() / "Output_DBP_Multi";
    string sensiCsvPath = (oreOutputDir / "sensitivity.csv").string();
    if (!boost::filesystem::exists(sensiCsvPath)) {
        BOOST_TEST_MESSAGE("Skipping test - ORE multi-probe output not found at " << sensiCsvPath);
        BOOST_TEST_MESSAGE("Run: python testdata/run_tests.py --ore-native <ore> first.");
        return;
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 1: Load ORE sensitivity config + build shift curves (USD + EUR)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1: Load ORE Config + Build Shift Curves ---");

    auto sensiData = QuantLib::ext::make_shared<ore::analytics::SensitivityScenarioData>();
    sensiData->fromFile((inputDir / "sensitivity.xml").string());

    DayCounter dc = Actual365Fixed();
    Date asof = Settings::instance().evaluationDate();

    // Helper: build shift curves for a given currency
    auto buildShiftCurves = [&](const string& ccy) {
        auto shiftIt = sensiData->discountCurveShiftData().find(ccy);
        BOOST_REQUIRE_MESSAGE(shiftIt != sensiData->discountCurveShiftData().end(),
                              "No DiscountCurve shift data for " << ccy);
        auto shiftData = shiftIt->second;

        vector<Time> smT = {0.0};
        for (auto& tenor : shiftData->shiftTenors)
            smT.push_back(dc.yearFraction(asof, asof + tenor));

        vector<Time> sT(smT.begin() + 1, smT.end());
        Real h = shiftData->shiftSize;

        vector<QuantLib::ext::shared_ptr<YieldTermStructure>> curves;
        for (Size j = 0; j < sT.size(); j++) {
            vector<Handle<Quote>> spreadQuotes;
            spreadQuotes.push_back(Handle<Quote>(QuantLib::ext::make_shared<SimpleQuote>(1.0)));
            for (Size k = 0; k < sT.size(); k++) {
                Real w = triangularWeight(sT[k], j, sT);
                Real spreadDF = std::exp(-w * h * sT[k]);
                spreadQuotes.push_back(Handle<Quote>(QuantLib::ext::make_shared<SimpleQuote>(spreadDF)));
            }
            curves.push_back(QuantLib::ext::make_shared<QuantExt::InterpolatedDiscountCurve2>(
                smT, spreadQuotes, dc,
                QuantExt::InterpolatedDiscountCurve2::Interpolation::logLinear,
                QuantExt::InterpolatedDiscountCurve2::Extrapolation::flatFwd));
        }

        struct ShiftCurveSet {
            vector<QuantLib::ext::shared_ptr<YieldTermStructure>> curves;
            vector<Time> shiftTimes;
            QuantLib::ext::shared_ptr<ore::analytics::SensitivityScenarioData::CurveShiftData> shiftData;
        };
        return ShiftCurveSet{curves, sT, shiftData};
    };

    auto usdShiftSet = buildShiftCurves("USD");
    auto eurShiftSet = buildShiftCurves("EUR");
    BOOST_TEST_MESSAGE("  Built " << usdShiftSet.curves.size() << " USD + "
                       << eurShiftSet.curves.size() << " EUR shift curves");

    // ═══════════════════════════════════════════════════════════════
    // Step 2: Parse ORE CSV output (per-trade, per-currency + FX)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: Parse ORE CSV ---");

    auto oreSensiRows = parseOreSensitivityCsv(sensiCsvPath);

    // Per-trade ORE deltas by currency: tradeId → ccy → (bucketIdx → delta)
    map<string, map<string, map<Size, Real>>> oreTradeDeltas;
    // Per-trade FX deltas: tradeId → fxPair → delta
    map<string, map<string, Real>> oreTradeFxDeltas;

    for (const auto& row : oreSensiRows) {
        if (abs(row.delta) < 1e-8) continue;
        if (row.factor1.find("DiscountCurve/") == 0) {
            // Parse: DiscountCurve/<CCY>/<idx>/<tenor>
            string rest = row.factor1.substr(string("DiscountCurve/").size());
            size_t slash1 = rest.find('/');
            if (slash1 == string::npos) continue;
            string ccy = rest.substr(0, slash1);
            Size bucketIdx = atoi(rest.substr(slash1 + 1).c_str());
            oreTradeDeltas[row.tradeId][ccy][bucketIdx] = row.delta;
        } else if (row.factor1.find("FXSpot/") == 0) {
            // Parse fxPair from FXSpot/<PAIR>/0/spot
            string rest = row.factor1.substr(string("FXSpot/").size());
            size_t slash1 = rest.find('/');
            string fxPair = (slash1 != string::npos) ? rest.substr(0, slash1) : rest;
            oreTradeFxDeltas[row.tradeId][fxPair] = row.delta;
        }
    }

    for (const auto& [tid, ccyMap] : oreTradeDeltas) {
        for (const auto& [ccy, buckets] : ccyMap) {
            Real total = 0.0;
            for (const auto& [idx, d] : buckets) total += d;
            BOOST_TEST_MESSAGE("    " << tid << " " << ccy << ": "
                               << buckets.size() << " buckets, total=" << fixed << setprecision(4) << total);
        }
    }
    for (const auto& [tid, fxMap] : oreTradeFxDeltas) {
        for (const auto& [fxPair, fxDelta] : fxMap) {
            BOOST_TEST_MESSAGE("    " << tid << " FX(" << fxPair << "): delta=" << fixed << setprecision(4) << fxDelta);
        }
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Run AADC worker on multi-probe portfolio (USD + EUR)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: AADC Worker ---");

    string portfolioXml = multiProbePortfolioXml();
    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");
    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE_EQUAL(tradeIds.size(), 6u);

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    BOOST_REQUIRE_EQUAL(allTradeIds.size(), 6u);

    // ORE base NPVs from npv.csv (for comparison)
    map<string, pair<double,double>> oreNpvs; // tradeId → (npvLocal, npvBase)
    {
        string npvCsvPath = (getSampleInputsDir() / "Output_DBP_Multi" / "npv.csv").string();
        ifstream npvFile(npvCsvPath);
        string line;
        while (getline(npvFile, line)) {
            if (line.empty() || line[0] == '#') continue;
            stringstream ss(line);
            string tradeId, tradeType, maturity, matTimeStr, npvStr, npvCcy, npvBaseStr;
            getline(ss, tradeId, ',');
            getline(ss, tradeType, ',');
            getline(ss, maturity, ',');
            getline(ss, matTimeStr, ',');
            getline(ss, npvStr, ',');
            getline(ss, npvCcy, ',');
            getline(ss, npvBaseStr, ',');
            oreNpvs[tradeId] = {atof(npvStr.c_str()), atof(npvBaseStr.c_str())};
        }
    }

    for (size_t i = 0; i < allTradeIds.size(); i++) {
        string tid = worker.getTradeStringId(allTradeIds[i]);
        BOOST_TEST_MESSAGE("  NPV(" << tid << ") = " << fixed << setprecision(6) << prices[i] << " USD");
        auto oreIt = oreNpvs.find(tid);
        if (oreIt != oreNpvs.end()) {
            double oreLocal = oreIt->second.first;
            double oreBase = oreIt->second.second;
            double aadcBase = prices[i];
            double diffPct = (std::abs(oreBase) > 1e-8) ? (aadcBase - oreBase) / oreBase * 100.0 : 0.0;
            BOOST_TEST_MESSAGE("    ORE: local=" << setprecision(6) << oreLocal
                               << "  base=" << oreBase << " USD  diff=" << setprecision(4) << diffPct << "%");
        }
    }

    // Build market input lookup
    auto marketData = worker.getMarketData();
    auto marketTimes = worker.getMarketInputTimes();
    auto marketTypes = worker.getMarketInputTypes();
    auto marketInputIds = worker.getMarketInputIds();
    map<string, size_t> marketNameToIdx;
    for (size_t i = 0; i < marketInputIds.size(); i++)
        marketNameToIdx[worker.getMarketInputName(marketInputIds[i])] = i;

    // Print FX and key market inputs
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Market inputs:");
    for (size_t i = 0; i < marketInputIds.size(); i++) {
        string name = worker.getMarketInputName(marketInputIds[i]);
        if (name.find("FX/") == 0 || i < 5) {
            BOOST_TEST_MESSAGE("    [" << i << "] " << name << " = " << fixed << setprecision(8) << marketData[i]
                               << "  type=" << static_cast<int>(marketTypes[i])
                               << "  time=" << marketTimes[i]);
        }
    }

    // Helper: collect DF sensitivities for a given currency
    auto collectDFSensis = [&](const vector<aadc_liverisk::SensitivityId>& ids,
                               const vector<double>& vals,
                               const string& ccyFilter) {
        struct DFSensi { Date date; Real dNPV_dDF; Real baseDF; string name; };
        vector<DFSensi> result;
        string yieldPrefix = "Yield/" + ccyFilter + "/";
        string discPrefix = "Discount/" + ccyFilter + "/";
        string idxPrefix = "IndexCurve/" + ccyFilter;
        string swapPrefix = "SwapDiscount/" + ccyFilter;

        for (size_t i = 0; i < ids.size(); i++) {
            if (abs(vals[i]) < 1e-12) continue;
            string name = worker.getSensitivityName(ids[i]);
            if (name.find(yieldPrefix) != 0 && name.find(discPrefix) != 0 &&
                name.find(idxPrefix) != 0 && name.find(swapPrefix) != 0)
                continue;
            size_t lastSlash = name.rfind('/');
            if (lastSlash == string::npos) continue;
            long serial = atol(name.substr(lastSlash + 1).c_str());
            if (serial <= 0) continue;
            auto it = marketNameToIdx.find(name);
            if (it == marketNameToIdx.end()) continue;
            size_t idx = it->second;
            Real baseDF = (marketTypes[idx] == aadc_liverisk::MarketInputType::DiscountFactor)
                              ? std::exp(-marketData[idx] * marketTimes[idx])
                              : marketData[idx];
            result.push_back({Date(serial), vals[i], baseDF, name});
        }
        return result;
    };

    // Helper: map DF sensitivities to ORE buckets using a shift curve set
    auto mapToOREBuckets = [&](const auto& dfSensis, const auto& shiftSet) {
        vector<Real> mapped(shiftSet.shiftTimes.size(), 0.0);
        for (Size j = 0; j < shiftSet.shiftTimes.size(); j++) {
            for (const auto& s : dfSensis) {
                Real spreadFactor = shiftSet.curves[j]->discount(s.date);
                mapped[j] += s.dNPV_dDF * s.baseDF * (spreadFactor - 1.0);
            }
        }
        return mapped;
    };

    // Helper: get FX sensitivities from a sensi vector (fxPair → dNPV/dFX)
    auto getFxSensis = [&](const vector<aadc_liverisk::SensitivityId>& ids,
                           const vector<double>& vals) -> map<string, double> {
        map<string, double> result;
        for (size_t i = 0; i < ids.size(); i++) {
            if (abs(vals[i]) < 1e-12) continue;
            string name = worker.getSensitivityName(ids[i]);
            if (name.find("FX/") == 0) {
                // Parse pair from "FX/<PAIR>"
                string fxPair = name.substr(3);
                result[fxPair] = vals[i];
            }
        }
        return result;
    };

    // ═══════════════════════════════════════════════════════════════
    // Step 4: Per-trade comparison (IR buckets + FX)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: Per-Trade DF→ORE Bucket Mapping ---");

    int totalCompared = 0, totalMatched = 0;
    int fxCompared = 0, fxMatched = 0;

    for (auto tid : allTradeIds) {
        string tradeStr = worker.getTradeStringId(tid);
        auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
        auto tradeSensiValues = worker.getTradeSensitivityValues(tid);

        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("  === " << tradeStr << " ===");

        // Check each currency
        for (const auto& ccyPair : vector<pair<string, decltype(usdShiftSet)*>>{{"USD", &usdShiftSet}, {"EUR", &eurShiftSet}}) {
            const string& ccy = ccyPair.first;
            const auto& shiftSet = *ccyPair.second;

            auto dfSensis = collectDFSensis(tradeSensiIds, tradeSensiValues, ccy);
            if (dfSensis.empty()) continue;
            auto mappedDeltas = mapToOREBuckets(dfSensis, shiftSet);

            auto oreIt = oreTradeDeltas.find(tradeStr);
            if (oreIt == oreTradeDeltas.end()) continue;
            auto ccyIt = oreIt->second.find(ccy);
            if (ccyIt == oreIt->second.end()) continue;

            BOOST_TEST_MESSAGE("    " << ccy << " (" << dfSensis.size() << " DF sensis):");
            Real mappedTotal = 0.0, oreTotal = 0.0;
            for (const auto& [bucketIdx, oreDelta] : ccyIt->second) {
                if (bucketIdx >= shiftSet.shiftTimes.size()) continue;
                Real mappedDelta = mappedDeltas[bucketIdx];
                Real relErr = (abs(oreDelta) > 1e-8)
                    ? abs(mappedDelta - oreDelta) / abs(oreDelta) : abs(mappedDelta);

                totalCompared++;
                Real absErr = abs(mappedDelta - oreDelta);
                bool pass = relErr < 1e-4 || absErr < 0.01;
                if (pass) totalMatched++;

                mappedTotal += mappedDelta;
                oreTotal += oreDelta;

                BOOST_TEST_MESSAGE("      [" << bucketIdx << "] "
                                   << shiftSet.shiftData->shiftTenors[bucketIdx]
                                   << "  ORE=" << fixed << setprecision(4) << oreDelta
                                   << "  AADC=" << mappedDelta
                                   << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                                   << "  absErr=" << absErr
                                   << (pass ? "" : "  *** FAIL"));
                BOOST_CHECK_MESSAGE(pass, tradeStr << " " << ccy << " bucket " << bucketIdx
                                    << " relErr=" << relErr * 100.0 << "% > 0.01%, absErr=" << absErr << " > 0.01");
            }
        }

        // FX delta comparison (per pair)
        auto oreFxIt = oreTradeFxDeltas.find(tradeStr);
        if (oreFxIt != oreTradeFxDeltas.end()) {
            auto aadcFxSensis = getFxSensis(tradeSensiIds, tradeSensiValues);

            for (const auto& [fxPair, oreFxDelta] : oreFxIt->second) {
                // ORE FX shift is Relative: shiftSize = 0.01 * FX_RATE
                // ORE delta = dNPV/dFX * shiftSize = dNPV/dFX * (FX * 0.01)
                auto fxShiftIt = sensiData->fxShiftData().find(fxPair);
                if (fxShiftIt == sensiData->fxShiftData().end()) continue;
                Real fxShiftSize = fxShiftIt->second->shiftSize;

                // Find FX rate from market inputs for this pair
                Real fxRate = 0.0;
                auto fxMktIt = marketNameToIdx.find("FX/" + fxPair);
                if (fxMktIt != marketNameToIdx.end())
                    fxRate = marketData[fxMktIt->second];

                Real aadcFxSensi = 0.0;
                auto aadcIt = aadcFxSensis.find(fxPair);
                if (aadcIt != aadcFxSensis.end())
                    aadcFxSensi = aadcIt->second;

                Real mappedFxDelta = aadcFxSensi * fxRate * fxShiftSize;

                fxCompared++;
                Real relErr = (abs(oreFxDelta) > 1e-8)
                    ? abs(mappedFxDelta - oreFxDelta) / abs(oreFxDelta) : abs(mappedFxDelta);
                bool pass = relErr < 1e-4;
                if (pass) fxMatched++;

                BOOST_TEST_MESSAGE("    FX(" << fxPair << "): ORE=" << fixed << setprecision(4) << oreFxDelta
                                   << "  AADC(dNPV/dFX)=" << scientific << setprecision(4) << aadcFxSensi
                                   << "  mapped=" << fixed << setprecision(4) << mappedFxDelta
                                   << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                                   << (pass ? "" : "  *** FAIL"));
                BOOST_CHECK_MESSAGE(pass, tradeStr << " FX(" << fxPair << ") relErr=" << relErr * 100.0 << "% > 0.01%");
            }
        }
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("  Per-trade IR buckets: " << totalMatched << "/" << totalCompared << " match (<0.01%)");
    BOOST_TEST_MESSAGE("  Per-trade FX deltas: " << fxMatched << "/" << fxCompared << " match (<0.01%)");

    // ═══════════════════════════════════════════════════════════════
    // Step 5: Scope-level comparison (USD + EUR + FX)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 5: Scope-Level Mapping ---");

    auto scopeSensiIds = worker.getSensitivityIdsForScope(defaultScope);
    auto scopeSensiValues = worker.getScopeSensitivityValues(defaultScope);

    for (const auto& ccyPair : vector<pair<string, decltype(usdShiftSet)*>>{{"USD", &usdShiftSet}, {"EUR", &eurShiftSet}}) {
        const string& ccy = ccyPair.first;
        const auto& shiftSet = *ccyPair.second;

        auto scopeDFSensis = collectDFSensis(scopeSensiIds, scopeSensiValues, ccy);
        auto scopeMappedDeltas = mapToOREBuckets(scopeDFSensis, shiftSet);

        // Aggregate ORE deltas for this currency
        map<Size, Real> oreAggDeltas;
        for (const auto& [tid, ccyMap] : oreTradeDeltas) {
            auto ccyIt = ccyMap.find(ccy);
            if (ccyIt == ccyMap.end()) continue;
            for (const auto& [idx, d] : ccyIt->second)
                oreAggDeltas[idx] += d;
        }

        if (oreAggDeltas.empty()) continue;

        BOOST_TEST_MESSAGE("  " << ccy << " scope (" << scopeDFSensis.size() << " DF sensis):");
        for (const auto& [bucketIdx, oreAggDelta] : oreAggDeltas) {
            if (bucketIdx >= shiftSet.shiftTimes.size()) continue;
            Real mappedDelta = scopeMappedDeltas[bucketIdx];
            Real relErr = (abs(oreAggDelta) > 1e-8)
                ? abs(mappedDelta - oreAggDelta) / abs(oreAggDelta) : abs(mappedDelta);

            bool pass = relErr < 1e-4;
            BOOST_TEST_MESSAGE("    [" << bucketIdx << "] "
                               << shiftSet.shiftData->shiftTenors[bucketIdx]
                               << "  ORE_agg=" << fixed << setprecision(4) << oreAggDelta
                               << "  AADC_scope=" << mappedDelta
                               << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                               << (pass ? "" : "  *** FAIL"));
            BOOST_CHECK_MESSAGE(pass, "Scope " << ccy << " bucket " << bucketIdx
                                << " relErr=" << relErr * 100.0 << "% > 0.01%");
        }
    }

    // Scope FX (per pair)
    auto scopeFxSensis = getFxSensis(scopeSensiIds, scopeSensiValues);
    // Aggregate ORE FX deltas by pair
    map<string, Real> oreAggFxByPair;
    for (const auto& [tid, fxMap] : oreTradeFxDeltas) {
        for (const auto& [fxPair, d] : fxMap)
            oreAggFxByPair[fxPair] += d;
    }
    for (const auto& [fxPair, oreAggFx] : oreAggFxByPair) {
        if (abs(oreAggFx) < 1e-8) continue;
        auto fxShiftIt = sensiData->fxShiftData().find(fxPair);
        if (fxShiftIt == sensiData->fxShiftData().end()) continue;
        Real fxShiftSize = fxShiftIt->second->shiftSize;

        Real fxRate = 0.0;
        auto fxMktIt = marketNameToIdx.find("FX/" + fxPair);
        if (fxMktIt != marketNameToIdx.end())
            fxRate = marketData[fxMktIt->second];

        Real scopeFxSensi = 0.0;
        auto scopeIt = scopeFxSensis.find(fxPair);
        if (scopeIt != scopeFxSensis.end())
            scopeFxSensi = scopeIt->second;

        Real mappedFxDelta = scopeFxSensi * fxRate * fxShiftSize;
        Real relErr = abs(mappedFxDelta - oreAggFx) / abs(oreAggFx);
        bool pass = relErr < 1e-4;
        BOOST_TEST_MESSAGE("  FX(" << fxPair << ") scope: ORE_agg=" << fixed << setprecision(4) << oreAggFx
                           << "  AADC_scope=" << mappedFxDelta
                           << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                           << (pass ? "" : "  *** FAIL"));
        BOOST_CHECK_MESSAGE(pass, "Scope FX(" << fxPair << ") relErr=" << relErr * 100.0 << "% > 0.01%");
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 6: Scope vs sum of trades consistency
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 6: Scope vs Sum-of-Trades Consistency ---");

    // Sum all per-trade mapped deltas (both currencies)
    int consistencyChecked = 0, consistencyPassed = 0;
    for (const auto& ccyPair : vector<pair<string, decltype(usdShiftSet)*>>{{"USD", &usdShiftSet}, {"EUR", &eurShiftSet}}) {
        const string& ccy = ccyPair.first;
        const auto& shiftSet = *ccyPair.second;

        vector<Real> sumTradeDeltas(shiftSet.shiftTimes.size(), 0.0);
        for (auto tid : allTradeIds) {
            auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
            auto tradeSensiValues = worker.getTradeSensitivityValues(tid);
            auto dfSensis = collectDFSensis(tradeSensiIds, tradeSensiValues, ccy);
            auto mapped = mapToOREBuckets(dfSensis, shiftSet);
            for (Size j = 0; j < shiftSet.shiftTimes.size(); j++)
                sumTradeDeltas[j] += mapped[j];
        }

        auto scopeDFSensis = collectDFSensis(scopeSensiIds, scopeSensiValues, ccy);
        auto scopeMappedDeltas = mapToOREBuckets(scopeDFSensis, shiftSet);

        for (Size j = 0; j < shiftSet.shiftTimes.size(); j++) {
            if (abs(scopeMappedDeltas[j]) < 1e-8 && abs(sumTradeDeltas[j]) < 1e-8) continue;
            Real ref = max(abs(scopeMappedDeltas[j]), abs(sumTradeDeltas[j]));
            Real relErr = abs(scopeMappedDeltas[j] - sumTradeDeltas[j]) / ref;

            consistencyChecked++;
            bool pass = relErr < 1e-6;
            if (pass) consistencyPassed++;

            if (!pass) {
                BOOST_TEST_MESSAGE("  " << ccy << " [" << j << "] scope=" << fixed << setprecision(6)
                                   << scopeMappedDeltas[j] << "  sumTrades=" << sumTradeDeltas[j]
                                   << "  relErr=" << scientific << relErr << "  *** FAIL");
            }
        }
    }

    BOOST_TEST_MESSAGE("  Scope vs sum-of-trades: " << consistencyPassed << "/" << consistencyChecked << " match (<1e-6)");
    BOOST_CHECK_EQUAL(consistencyPassed, consistencyChecked);

    // ═══════════════════════════════════════════════════════════════
    // Summary
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Summary ===");
    BOOST_TEST_MESSAGE("  Trades: " << allTradeIds.size() << " (4 USD + 2 EUR)");
    BOOST_TEST_MESSAGE("  Per-trade IR buckets: " << totalMatched << "/" << totalCompared << " match (<0.01%)");
    BOOST_TEST_MESSAGE("  Per-trade FX deltas: " << fxMatched << "/" << fxCompared << " match (<0.01%)");
    BOOST_TEST_MESSAGE("  Scope vs sum-of-trades: " << consistencyPassed << "/" << consistencyChecked << " exact match");
}

BOOST_AUTO_TEST_SUITE_END()
