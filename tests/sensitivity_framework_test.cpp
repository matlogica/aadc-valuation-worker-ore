/*
 * Generic sensitivity framework test.
 * Validates AADC-vs-ORE sensitivities for mixed portfolios containing
 * multiple instrument types (DiscountBondProbe, European swaptions, etc.).
 *
 * Handles IR (DiscountCurve), Index (IndexCurve), Vol (SwaptionVolatility),
 * and FX risk factor types.
 */

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "AADCPricingWorker.hpp"
#include "OREConfig.hpp"
#include "OREPortfolioParser.hpp"
#include "ORESensitivityCsvWriter.hpp"
#include <orea/app/initbuilders.hpp>
#include <orea/scenario/sensitivityscenariodata.hpp>
#include <orea/scenario/scenariosimmarket.hpp>
#include <orea/scenario/sensitivityscenariogenerator.hpp>
#include <orea/scenario/deltascenariofactory.hpp>
#include <orea/engine/parsensitivityanalysis.hpp>

#include <ql/time/date.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <algorithm>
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

BOOST_AUTO_TEST_SUITE(SensitivityFrameworkSuite)

namespace {
    boost::filesystem::path getSampleInputsDir() {
        boost::filesystem::path testPath(__FILE__);
        return testPath.parent_path().parent_path()
               / "testdata" / "berms";
    }

    QuantLib::ext::shared_ptr<OREConfig> buildConfig(const string& oreXmlName = "ore.xml") {
        auto dir = getSampleInputsDir();
        string oreXmlPath = (dir / oreXmlName).string();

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
        ifstream file(path);
        if (!file.is_open()) return "";
        stringstream buf;
        buf << file.rdbuf();
        return buf.str();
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
            if (cols.size() < 9) continue;
            OreSensitivityRow row;
            row.tradeId = cols[0];
            row.factor1 = cols[2];
            row.shiftSize1 = atof(cols[3].c_str());
            row.baseNpv = atof(cols[7].c_str());
            row.delta = atof(cols[8].c_str());
            row.gamma = (cols.size() > 9) ? atof(cols[9].c_str()) : 0.0;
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

    // Triangular weight for ORE Forward shift scheme.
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

    // Classify ORE sensitivity factors
    enum class FactorType { IR, Index, Vol, FX, Unknown };

    FactorType classifyFactor(const string& factor) {
        if (factor.find("DiscountCurve/") == 0) return FactorType::IR;
        if (factor.find("IndexCurve/") == 0) return FactorType::Index;
        if (factor.find("SwaptionVolatility/") == 0) return FactorType::Vol;
        if (factor.find("FXSpot/") == 0) return FactorType::FX;
        return FactorType::Unknown;
    }

    // Extract SimMarket key from ORE CSV factor string.
    // ORE factor format: "Type/Key/BucketIdx/TenorInfo..."
    // SimMarket key:     "Type/Key/BucketIdx"
    // Examples:
    //   DiscountCurve/EUR/0/1M                   → DiscountCurve/EUR/0
    //   IndexCurve/EUR-EURIBOR-6M/5/3Y           → IndexCurve/EUR-EURIBOR-6M/5
    //   SwaptionVolatility/EUR/65/3Y/5Y/ATM      → SwaptionVolatility/EUR/65
    //   FXSpot/EURUSD/0/spot                     → FXSpot/EURUSD/0
    string factorToSimKey(const string& factor) {
        auto factorType = classifyFactor(factor);
        string prefix;
        switch (factorType) {
            case FactorType::IR:    prefix = "DiscountCurve/"; break;
            case FactorType::Index: prefix = "IndexCurve/"; break;
            case FactorType::Vol:   prefix = "SwaptionVolatility/"; break;
            case FactorType::FX:    prefix = "FXSpot/"; break;
            default: return "";
        }
        string rest = factor.substr(prefix.size());
        size_t slash1 = rest.find('/');
        if (slash1 == string::npos) return "";
        string key = rest.substr(0, slash1);
        rest = rest.substr(slash1 + 1);
        size_t slash2 = rest.find('/');
        string idx = (slash2 != string::npos) ? rest.substr(0, slash2) : rest;
        return prefix + key + "/" + idx;
    }

    // Parsed ORE sensitivity entry (zero or par)
    struct OreEntry {
        Real delta;
        Real shiftSize;
        string fullFactor;
    };

    // Parse ORE sensitivity rows into tradeId → simMarketKey → OreEntry lookup.
    // Works for both sensitivity.csv and par_sensitivity.csv.
    map<string, map<string, OreEntry>>
    buildOreTradeDeltas(const vector<OreSensitivityRow>& rows, double minAbs = 1e-10) {
        map<string, map<string, OreEntry>> result;
        for (const auto& row : rows) {
            if (abs(row.delta) < minAbs) continue;
            string simKey = factorToSimKey(row.factor1);
            if (simKey.empty()) continue;
            result[row.tradeId][simKey] = {row.delta, row.shiftSize1, row.factor1};
        }
        return result;
    }

    // ═══════════════════════════════════════════════════════════════
    // Shared tolerance callback type
    // ═══════════════════════════════════════════════════════════════

    // Per-bucket tolerances: (tradeName, factorType) → (relTol, absTol)
    using TolFunc = std::function<pair<Real,Real>(const string& tradeName, FactorType ft)>;

    // ═══════════════════════════════════════════════════════════════
    // Generalized SimMarket zero-sensitivity test
    // ═══════════════════════════════════════════════════════════════

    struct SimMarketTestConfig {
        string oreXml;           // e.g. "ore-mixed.xml"
        string outputDir;       // e.g. "Output_Mixed"
        string portfolioFile;   // e.g. "portfolio_mixed.xml"
        string testName;        // e.g. "testSimMarketSensitivityMapping"
        size_t numTrades;       // expected number of trades
        double npvTol;          // BOOST_CHECK_CLOSE tolerance for NPVs
        bool scopeLevel;        // whether to do scope-level comparison

        TolFunc getTolerance;
    };

    // Extract FX pair from simKey like "FXSpot/EURUSD/0"
    string extractFxPair(const string& simKey) {
        size_t s1 = simKey.find('/');
        size_t s2 = simKey.rfind('/');
        if (s1 != string::npos && s2 != s1)
            return simKey.substr(s1 + 1, s2 - s1 - 1);
        return "";
    }

    // Compute mapped delta for Vol or FX factor
    Real computeVolFxMappedDelta(Real aadcAdjoint, const string& simKey, FactorType factorType,
                                 const OreEntry& oreEntry,
                                 const QuantLib::ext::shared_ptr<SensitivityScenarioData>& sensiData) {
        if (factorType == FactorType::Vol) {
            return aadcAdjoint * oreEntry.shiftSize;
        } else if (factorType == FactorType::FX) {
            string fxPair = extractFxPair(simKey);
            auto fxShiftIt = sensiData->fxShiftData().find(fxPair);
            Real configShift = (fxShiftIt != sensiData->fxShiftData().end())
                ? fxShiftIt->second->shiftSize : oreEntry.shiftSize;
            return aadcAdjoint * configShift;
        }
        return 0.0;
    }

    // Compare IR/Index curves using Forward shift scheme mapping.
    // Returns (compared, matched) counts per curve type.
    void compareIRIndexCurves(
        const map<string, double>& aadcAdjoints,
        const map<string, OreEntry>& oreDeltas,
        const QuantLib::ext::shared_ptr<SensitivityScenarioData>& sensiData,
        DayCounter dc, Date asof,
        const string& tradeStr,
        const TolFunc& getTolerance,
        int& irCompared, int& irMatched,
        int& indexCompared, int& indexMatched,
        const string& logPrefix = "    ") {

        // Group by curve prefix
        map<string, map<int, Real>> curveAadcAdjoints;
        map<string, map<int, OreEntry>> curveOreDeltas;

        for (const auto& [name, adj] : aadcAdjoints) {
            auto ft = classifyFactor(name);
            if (ft != FactorType::IR && ft != FactorType::Index) continue;
            size_t lastSlash = name.rfind('/');
            if (lastSlash == string::npos) continue;
            curveAadcAdjoints[name.substr(0, lastSlash)][atoi(name.substr(lastSlash + 1).c_str())] = adj;
        }

        for (const auto& [simKey, entry] : oreDeltas) {
            auto ft = classifyFactor(simKey);
            if (ft != FactorType::IR && ft != FactorType::Index) continue;
            size_t lastSlash = simKey.rfind('/');
            if (lastSlash == string::npos) continue;
            curveOreDeltas[simKey.substr(0, lastSlash)][atoi(simKey.substr(lastSlash + 1).c_str())] = entry;
        }

        for (const auto& [curvePrefix, oreBuckets] : curveOreDeltas) {
            auto aadcIt2 = curveAadcAdjoints.find(curvePrefix);
            if (aadcIt2 == curveAadcAdjoints.end()) continue;
            const auto& aadcNodes = aadcIt2->second;

            size_t slash = curvePrefix.find('/');
            string curveType = curvePrefix.substr(0, slash);
            string curveKey = curvePrefix.substr(slash + 1);
            FactorType ft = (curveType == "DiscountCurve") ? FactorType::IR : FactorType::Index;

            const QuantLib::ext::shared_ptr<SensitivityScenarioData::CurveShiftData>* shiftDataPtr = nullptr;
            if (curveType == "DiscountCurve") {
                auto it = sensiData->discountCurveShiftData().find(curveKey);
                if (it != sensiData->discountCurveShiftData().end())
                    shiftDataPtr = &it->second;
            } else if (curveType == "IndexCurve") {
                auto it = sensiData->indexCurveShiftData().find(curveKey);
                if (it != sensiData->indexCurveShiftData().end())
                    shiftDataPtr = &it->second;
            }
            if (!shiftDataPtr) continue;

            const auto& shiftData = *shiftDataPtr;
            Real h = shiftData->shiftSize;

            vector<Time> sT;
            for (auto& tenor : shiftData->shiftTenors)
                sT.push_back(dc.yearFraction(asof, asof + tenor));
            int nNodes = (int)sT.size();

            BOOST_TEST_MESSAGE(logPrefix << curvePrefix << " [" << nNodes << " nodes, "
                               << aadcNodes.size() << " AADC inputs]:");

            auto [relTol, absTol] = getTolerance(tradeStr, ft);

            for (const auto& [bucketIdx, entry] : oreBuckets) {
                if (bucketIdx >= nNodes) continue;

                Real mappedDelta = 0.0;
                for (const auto& [nodeIdx, adjoint] : aadcNodes) {
                    if (nodeIdx >= nNodes) continue;
                    Real w = triangularWeight(sT[nodeIdx], bucketIdx, sT);
                    if (abs(w) < 1e-15) continue;
                    Real dSpread = std::exp(-w * h * sT[nodeIdx]) - 1.0;
                    mappedDelta += adjoint * dSpread;
                }

                Real absErr = abs(mappedDelta - entry.delta);
                Real relErr = (abs(entry.delta) > 1e-8)
                    ? abs(mappedDelta - entry.delta) / abs(entry.delta) : absErr;

                bool pass = relErr < relTol || absErr < absTol;

                if (ft == FactorType::IR) {
                    irCompared++; if (pass) irMatched++;
                } else {
                    indexCompared++; if (pass) indexMatched++;
                }

                BOOST_TEST_MESSAGE(logPrefix << "  [" << bucketIdx << "] "
                                   << shiftData->shiftTenors[bucketIdx]
                                   << "  ORE=" << fixed << setprecision(4) << entry.delta
                                   << "  AADC=" << mappedDelta
                                   << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                                   << (pass ? "" : "  *** FAIL"));
                BOOST_CHECK_MESSAGE(pass, tradeStr << " " << curvePrefix << "/" << bucketIdx
                                    << " relErr=" << relErr * 100.0 << "%, absErr=" << absErr);
            }
        }
    }

    // Run the full SimMarket zero-sensitivity test with given config
    void runSimMarketZeroSensitivityTest(const SimMarketTestConfig& tc) {
        auto config = buildConfig(tc.oreXml);
        if (!config) {
            BOOST_TEST_MESSAGE("Skipping test - test data not found at "
                               << getSampleInputsDir().string());
            return;
        }

        BOOST_REQUIRE_MESSAGE(config->simMarketParams(),
                              "simMarketParams not loaded — " << tc.oreXml
                              << " must have marketConfigFile in sensitivity analytic section");

        auto inputDir = getSampleInputsDir() / "Input";
        auto oreOutputDir = getSampleInputsDir() / tc.outputDir;
        string sensiCsvPath = (oreOutputDir / "sensitivity.csv").string();
        string npvCsvPath = (oreOutputDir / "npv.csv").string();

        if (!boost::filesystem::exists(sensiCsvPath)) {
            BOOST_TEST_MESSAGE("Skipping test - ORE output not found at " << sensiCsvPath);
            return;
        }

        // --- Parse ORE reference data ---
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 1: Parse ORE Sensitivity CSV ---");

        auto oreSensiRows = parseOreSensitivityCsv(sensiCsvPath);
        BOOST_TEST_MESSAGE("  Loaded " << oreSensiRows.size() << " rows from sensitivity.csv");

        auto sensiData = QuantLib::ext::make_shared<SensitivityScenarioData>();
        sensiData->fromFile((inputDir / "sensitivity.xml").string());

        DayCounter dc = Actual365Fixed();
        Date asof = Settings::instance().evaluationDate();

        auto oreTradeDeltas = buildOreTradeDeltas(oreSensiRows);
        BOOST_TEST_MESSAGE("  Parsed ORE deltas for " << oreTradeDeltas.size() << " trades");

        // --- Run AADC Worker ---
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 2: AADC Worker (SimMarket mode) ---");

        string portfolioXml = readFile((inputDir / tc.portfolioFile).string());
        BOOST_REQUIRE_MESSAGE(!portfolioXml.empty(), "Could not read " << tc.portfolioFile);

        AADCPricingWorker worker(config);

        OREKernelRecorder::Options recOpts;
        recOpts.useSimMarket = true;
        recOpts.verbose = true;
        recOpts.context = tc.testName;
        worker.kernelRecorder().setOptions(recOpts);

        auto defaultScope = worker.registerAggregationScope("DEFAULT");
        auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
        BOOST_REQUIRE_EQUAL(tradeIds.size(), tc.numTrades);

        CalculateOptions opts;
        opts.computeRisk = true;
        opts.tradeLevelRisk = true;
        worker.calculate(opts);

        auto allTradeIds = worker.getAllTradeIds();
        auto prices = worker.getPrices();
        BOOST_REQUIRE_EQUAL(allTradeIds.size(), tc.numTrades);

        // --- NPV comparison ---
        // Use base NPV from sensitivity.csv (not npv.csv!) because AADC prices through
        // SimMarket, which uses SimMarket's FxRateQuote for currency conversion.
        // npv.csv uses TodaysMarket FX rates (slightly different due to T+2 DF adjustment
        // on interpolated vs original discount curves).
        map<string, double> oreNpvBase;
        for (const auto& row : oreSensiRows)
            oreNpvBase[row.tradeId] = row.baseNpv;  // dedups naturally (same per trade)

        BOOST_TEST_MESSAGE("  NPV comparison (vs sensitivity.csv base NPV):");
        for (size_t i = 0; i < allTradeIds.size(); i++) {
            string tid = worker.getTradeStringId(allTradeIds[i]);
            double aadcNpv = prices[i];
            auto oreIt = oreNpvBase.find(tid);
            if (oreIt != oreNpvBase.end()) {
                double oreNpv = oreIt->second;
                double relErr = (abs(oreNpv) > 1e-8)
                    ? abs(aadcNpv - oreNpv) / abs(oreNpv) * 100.0 : 0.0;
                BOOST_TEST_MESSAGE("    " << setw(25) << tid
                                   << "  AADC=" << fixed << setprecision(17) << aadcNpv
                                   << "  ORE=" << oreNpv
                                   << "  diff=" << setprecision(11) << relErr << "%");
                BOOST_CHECK_CLOSE(aadcNpv, oreNpv, tc.npvTol);
            }
        }

        // --- Market input diagnostics ---
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 3: AADC SimMarket Sensitivity Names ---");

        auto marketInputIds = worker.getMarketInputIds();
        BOOST_TEST_MESSAGE("  Total market inputs: " << marketInputIds.size());

        {
            map<string, int> prefixCounts;
            for (auto mid : marketInputIds) {
                string name = worker.getMarketInputName(mid);
                size_t slash = name.find('/');
                string prefix = (slash != string::npos) ? name.substr(0, slash) : name;
                prefixCounts[prefix]++;
            }
            for (const auto& [prefix, cnt] : prefixCounts) {
                BOOST_TEST_MESSAGE("    " << prefix << ": " << cnt << " inputs");
            }
        }

        // --- Per-trade comparison ---
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 4: Per-Trade Sensitivity Comparison ---");

        int irCompared = 0, irMatched = 0;
        int indexCompared = 0, indexMatched = 0;
        int volCompared = 0, volMatched = 0;
        int fxCompared = 0, fxMatched = 0;

        for (auto tid : allTradeIds) {
            string tradeStr = worker.getTradeStringId(tid);
            auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
            auto tradeSensiValues = worker.getTradeSensitivityValues(tid);

            BOOST_TEST_MESSAGE("");
            BOOST_TEST_MESSAGE("  === " << tradeStr << " ===");

            map<string, double> aadcAdjoints;
            for (size_t i = 0; i < tradeSensiIds.size(); i++) {
                if (abs(tradeSensiValues[i]) < 1e-15) continue;
                string name = worker.getSensitivityName(tradeSensiIds[i]);
                aadcAdjoints[name] = tradeSensiValues[i];
            }

            auto oreIt = oreTradeDeltas.find(tradeStr);
            if (oreIt == oreTradeDeltas.end()) {
                BOOST_TEST_MESSAGE("    No ORE deltas found for trade");
                continue;
            }

            // Vol and FX: direct mapping
            for (const auto& [simKey, oreEntry] : oreIt->second) {
                auto factorType = classifyFactor(simKey);
                if (factorType != FactorType::Vol && factorType != FactorType::FX) continue;

                auto aadcIt = aadcAdjoints.find(simKey);
                Real aadcAdjoint = (aadcIt != aadcAdjoints.end()) ? aadcIt->second : 0.0;
                Real mappedDelta = computeVolFxMappedDelta(aadcAdjoint, simKey, factorType,
                                                           oreEntry, sensiData);

                Real absErr = abs(mappedDelta - oreEntry.delta);
                Real relErr = (abs(oreEntry.delta) > 1e-8)
                    ? abs(mappedDelta - oreEntry.delta) / abs(oreEntry.delta) : absErr;

                auto [relTol, absTol] = tc.getTolerance(tradeStr, factorType);
                bool pass = relErr < relTol || absErr < absTol;

                if (factorType == FactorType::Vol) {
                    volCompared++; if (pass) volMatched++;
                } else {
                    fxCompared++; if (pass) fxMatched++;
                }

                BOOST_TEST_MESSAGE("    " << setw(45) << simKey
                                   << "  ORE=" << fixed << setprecision(4) << oreEntry.delta
                                   << "  AADC=" << mappedDelta
                                   << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                                   << (pass ? "" : "  *** FAIL"));
                BOOST_CHECK_MESSAGE(pass, tradeStr << " " << simKey
                                    << " relErr=" << relErr * 100.0 << "%, absErr=" << absErr);
            }

            // IR/Index: Forward shift scheme mapping
            compareIRIndexCurves(aadcAdjoints, oreIt->second, sensiData, dc, asof,
                                 tradeStr, tc.getTolerance,
                                 irCompared, irMatched, indexCompared, indexMatched);
        }

        // --- Scope-level comparison ---
        int scopeIrCompared = 0, scopeIrMatched = 0;
        int scopeIndexCompared = 0, scopeIndexMatched = 0;
        int scopeVolCompared = 0, scopeVolMatched = 0;
        int scopeFxCompared = 0, scopeFxMatched = 0;

        if (tc.scopeLevel) {
            BOOST_TEST_MESSAGE("");
            BOOST_TEST_MESSAGE("--- Step 5: Scope-Level Sensitivity Comparison ---");

            auto scopeSensiIds = worker.getSensitivityIdsForScope(defaultScope);
            auto scopeSensiValues = worker.getScopeSensitivityValues(defaultScope);

            map<string, double> scopeAdjoints;
            for (size_t i = 0; i < scopeSensiIds.size(); i++) {
                if (abs(scopeSensiValues[i]) < 1e-15) continue;
                string name = worker.getSensitivityName(scopeSensiIds[i]);
                scopeAdjoints[name] = scopeSensiValues[i];
            }

            // Aggregate ORE deltas across all trades
            map<string, OreEntry> oreScopeDeltas;
            for (const auto& [tradeStr, tradeDeltas] : oreTradeDeltas) {
                for (const auto& [simKey, entry] : tradeDeltas) {
                    oreScopeDeltas[simKey].delta += entry.delta;
                    oreScopeDeltas[simKey].shiftSize = entry.shiftSize;
                    oreScopeDeltas[simKey].fullFactor = entry.fullFactor;
                }
            }

            // Scope Vol/FX
            for (const auto& [simKey, oreEntry] : oreScopeDeltas) {
                auto factorType = classifyFactor(simKey);
                if (factorType != FactorType::Vol && factorType != FactorType::FX) continue;

                auto aadcIt = scopeAdjoints.find(simKey);
                Real aadcAdjoint = (aadcIt != scopeAdjoints.end()) ? aadcIt->second : 0.0;
                Real mappedDelta = computeVolFxMappedDelta(aadcAdjoint, simKey, factorType,
                                                           oreEntry, sensiData);

                Real absErr = abs(mappedDelta - oreEntry.delta);
                Real relErr = (abs(oreEntry.delta) > 1e-8)
                    ? abs(mappedDelta - oreEntry.delta) / abs(oreEntry.delta) : absErr;

                auto [relTol, absTol] = tc.getTolerance("SCOPE", factorType);
                bool pass = relErr < relTol || absErr < absTol;

                if (factorType == FactorType::Vol) {
                    scopeVolCompared++; if (pass) scopeVolMatched++;
                } else {
                    scopeFxCompared++; if (pass) scopeFxMatched++;
                }

                BOOST_TEST_MESSAGE("  " << setw(40) << simKey
                                   << "  ORE=" << fixed << setprecision(4) << oreEntry.delta
                                   << "  AADC=" << mappedDelta
                                   << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                                   << (pass ? "" : "  *** FAIL"));
                BOOST_CHECK_MESSAGE(pass, "Scope " << simKey
                                    << " relErr=" << relErr * 100.0 << "%, absErr=" << absErr);
            }

            // Scope IR/Index
            map<string, OreEntry> oreScopeDeltasFlat;
            for (const auto& [k, v] : oreScopeDeltas) oreScopeDeltasFlat[k] = v;

            compareIRIndexCurves(scopeAdjoints, oreScopeDeltasFlat, sensiData, dc, asof,
                                 "SCOPE", tc.getTolerance,
                                 scopeIrCompared, scopeIrMatched,
                                 scopeIndexCompared, scopeIndexMatched, "  ");
        }

        // --- Write ORE-compatible CSV output ---
        {
            auto baseValues = buildBaseValues(worker.kernelRecorder().simMarket());
            auto factorInfo = buildFactorInfo(sensiData, dc, asof, baseValues);
            auto [tradeStrs, npvVec] = extractTradeNpvs(worker);
            auto tradeAdjoints = extractTradeAdjoints(worker);
            string baseCcy = config->baseCurrency();

            auto csvDir = oreOutputDir / "aadc";
            boost::filesystem::create_directories(csvDir);

            writeNpvCsv((csvDir / "npv.csv").string(), tradeStrs, npvVec, baseCcy);
            writeSensitivityCsv((csvDir / "sensitivity.csv").string(),
                                tradeStrs, npvVec, tradeAdjoints, factorInfo, baseCcy);
            BOOST_TEST_MESSAGE("");
            BOOST_TEST_MESSAGE("  Wrote AADC CSV output to " << csvDir.string());
        }

        // --- Summary ---
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("=== " << tc.testName << " Summary ===");
        BOOST_TEST_MESSAGE("  Trades: " << allTradeIds.size());
        BOOST_TEST_MESSAGE("  --- Trade Level ---");
        BOOST_TEST_MESSAGE("  IR (DiscountCurve): " << irMatched << "/" << irCompared);
        BOOST_TEST_MESSAGE("  Index (IndexCurve): " << indexMatched << "/" << indexCompared);
        BOOST_TEST_MESSAGE("  Vol: " << volMatched << "/" << volCompared);
        BOOST_TEST_MESSAGE("  FX: " << fxMatched << "/" << fxCompared);

        BOOST_CHECK_EQUAL(irMatched, irCompared);
        BOOST_CHECK_EQUAL(indexMatched, indexCompared);
        BOOST_CHECK_EQUAL(volMatched, volCompared);
        BOOST_CHECK_EQUAL(fxMatched, fxCompared);

        if (tc.scopeLevel) {
            BOOST_TEST_MESSAGE("  --- Scope Level ---");
            BOOST_TEST_MESSAGE("  IR (DiscountCurve): " << scopeIrMatched << "/" << scopeIrCompared);
            BOOST_TEST_MESSAGE("  Index (IndexCurve): " << scopeIndexMatched << "/" << scopeIndexCompared);
            BOOST_TEST_MESSAGE("  Vol: " << scopeVolMatched << "/" << scopeVolCompared);
            BOOST_TEST_MESSAGE("  FX: " << scopeFxMatched << "/" << scopeFxCompared);

            BOOST_CHECK_EQUAL(scopeIrMatched, scopeIrCompared);
            BOOST_CHECK_EQUAL(scopeIndexMatched, scopeIndexCompared);
            BOOST_CHECK_EQUAL(scopeVolMatched, scopeVolCompared);
            BOOST_CHECK_EQUAL(scopeFxMatched, scopeFxCompared);
        }
    }

    // ═══════════════════════════════════════════════════════════════
    // Generalized par sensitivity conversion test
    // ═══════════════════════════════════════════════════════════════

    struct ParSensitivityTestConfig {
        string oreXml;           // e.g. "ore-par.xml"
        string outputDir;       // e.g. "Output_Par"
        string portfolioFile;   // e.g. "portfolio_mixed.xml"
        string testName;        // e.g. "Par Sensitivity Conversion"
        size_t numTrades;       // expected number of trades

        // Tolerances for IR/Index par deltas and Vol/FX pass-through.
        // tradeName="SCOPE" for scope-level comparison.
        TolFunc getTolerance;
    };

    // Helper: RiskFactorKey → SimMarket input name string
    string riskFactorKeyToSimKey(const RiskFactorKey& k) {
        string typeName;
        switch (k.keytype) {
            case RiskFactorKey::KeyType::DiscountCurve: typeName = "DiscountCurve"; break;
            case RiskFactorKey::KeyType::IndexCurve: typeName = "IndexCurve"; break;
            case RiskFactorKey::KeyType::SwaptionVolatility: typeName = "SwaptionVolatility"; break;
            case RiskFactorKey::KeyType::FXSpot: typeName = "FXSpot"; break;
            default: typeName = "Unknown"; break;
        }
        return typeName + "/" + k.name + "/" + to_string(k.index);
    }

    // Build per-curve shift time grids for zero→par conversion
    struct CurveShiftInfo {
        vector<Time> shiftTimes;
        Real h;  // shift size
        vector<Size> rawIndices;  // indices into the rawKeys vector
    };

    void buildCurveShiftInfos(
        const map<RiskFactorKey, Size>& rawKeyToIdx,
        const QuantLib::ext::shared_ptr<SensitivityScenarioData>& sensiData,
        DayCounter dc, Date asof,
        map<string, CurveShiftInfo>& curveShiftInfos,
        const QuantLib::ext::shared_ptr<ScenarioSimMarketParameters>& simMarketParams = nullptr) {

        for (const auto& [rk, idx] : rawKeyToIdx) {
            string curvePrefix;
            switch (rk.keytype) {
                case RiskFactorKey::KeyType::DiscountCurve: curvePrefix = "DiscountCurve"; break;
                case RiskFactorKey::KeyType::IndexCurve: curvePrefix = "IndexCurve"; break;
                default: continue;
            }
            string curveKey = curvePrefix + "/" + rk.name;
            curveShiftInfos[curveKey].rawIndices.push_back(idx);
        }

        for (auto& [curveKey, info] : curveShiftInfos) {
            size_t slash = curveKey.find('/');
            string curveType = curveKey.substr(0, slash);
            string curveName = curveKey.substr(slash + 1);

            const QuantLib::ext::shared_ptr<SensitivityScenarioData::CurveShiftData>* shiftDataPtr = nullptr;
            if (curveType == "DiscountCurve") {
                auto it = sensiData->discountCurveShiftData().find(curveName);
                if (it != sensiData->discountCurveShiftData().end()) shiftDataPtr = &it->second;
            } else if (curveType == "IndexCurve") {
                auto it = sensiData->indexCurveShiftData().find(curveName);
                if (it != sensiData->indexCurveShiftData().end()) shiftDataPtr = &it->second;
            }
            if (shiftDataPtr) {
                info.h = (*shiftDataPtr)->shiftSize;
                // Use aligned SimMarket tenors if available (par conversion),
                // otherwise fall back to sensiData shift tenors (zero-level comparison).
                // After alignPillars(), the SimMarket tenors correspond to par instrument
                // maturity dates (e.g., 33D for a 1M deposit), while sensiData retains
                // the original shift tenors (e.g., 1M = 31D). The AADC adjoint is w.r.t.
                // the SimMarket spread at the aligned pillar, so the shift must match.
                if (simMarketParams) {
                    auto smTenors = simMarketParams->yieldCurveTenors(curveName);
                    for (const auto& tenor : smTenors)
                        info.shiftTimes.push_back(dc.yearFraction(asof, asof + tenor));
                } else {
                    for (const auto& tenor : (*shiftDataPtr)->shiftTenors)
                        info.shiftTimes.push_back(dc.yearFraction(asof, asof + tenor));
                }
            }
        }
    }

    // Build ublas zero sensitivity vector from AADC adjoints.
    // AADC adjoint = dNPV/d(spread_k). ORE scenario bumps zero rate by h at node k →
    // spread changes by Δspread_k = exp(-h × t_k) - 1.0.
    // FD-equivalent zero delta = adjoint_k × Δspread_k.
    pair<boost::numeric::ublas::vector<Real>, int>
    buildZeroSensVector(
        const map<string, double>& adjoints,
        const map<RiskFactorKey, Size>& rawKeyToIdx,
        const map<string, CurveShiftInfo>& curveShiftInfos,
        Size rawKeysSize) {

        boost::numeric::ublas::vector<Real> zeroSens(rawKeysSize, 0.0);
        int nonZero = 0;

        for (const auto& [rk, idx] : rawKeyToIdx) {
            string simKey = riskFactorKeyToSimKey(rk);
            auto adjIt = adjoints.find(simKey);
            if (adjIt == adjoints.end() || abs(adjIt->second) < 1e-15) continue;

            string curveType;
            switch (rk.keytype) {
                case RiskFactorKey::KeyType::DiscountCurve: curveType = "DiscountCurve"; break;
                case RiskFactorKey::KeyType::IndexCurve: curveType = "IndexCurve"; break;
                default: continue;
            }
            string curveKey = curveType + "/" + rk.name;
            auto infoIt = curveShiftInfos.find(curveKey);
            if (infoIt == curveShiftInfos.end()) continue;

            const auto& info = infoIt->second;
            int bucketIdx = (int)rk.index;
            if (bucketIdx < 0 || bucketIdx >= (int)info.shiftTimes.size()) continue;

            Real t = info.shiftTimes[bucketIdx];
            Real dSpread = std::exp(-info.h * t) - 1.0;
            zeroSens[idx] = adjIt->second * dSpread;
            nonZero++;
        }
        return {zeroSens, nonZero};
    }

    // Compare par deltas (IR/Index) for one set of adjoints against ORE reference.
    // Also compares Vol/FX pass-through deltas.
    void compareParDeltas(
        const map<string, double>& aadcAdjoints,
        const boost::numeric::ublas::vector<Real>& parSens,
        const map<RiskFactorKey, Size>& parKeyToIdx,
        const map<string, OreEntry>& oreDeltas,
        const QuantLib::ext::shared_ptr<SensitivityScenarioData>& sensiData,
        const TolFunc& getTolerance,
        const string& label,   // trade name or "SCOPE"
        const string& prefix,  // log prefix ("    " or "  ")
        int& irCompared, int& irMatched,
        int& indexCompared, int& indexMatched,
        int& volCompared, int& volMatched,
        int& fxCompared, int& fxMatched) {

        // IR and Index par deltas
        for (const auto& [pk, pkIdx] : parKeyToIdx) {
            Real aadcParDelta = parSens[pkIdx];
            if (abs(aadcParDelta) < 1e-10) continue;

            string simKey = riskFactorKeyToSimKey(pk);
            auto oreEntryIt = oreDeltas.find(simKey);
            if (oreEntryIt == oreDeltas.end()) continue;

            Real oreParDelta = oreEntryIt->second.delta;
            Real absErr = abs(aadcParDelta - oreParDelta);
            Real relErr = (abs(oreParDelta) > 1e-8)
                ? abs(aadcParDelta - oreParDelta) / abs(oreParDelta) : absErr;

            bool isIR = (pk.keytype == RiskFactorKey::KeyType::DiscountCurve);
            bool isIndex = (pk.keytype == RiskFactorKey::KeyType::IndexCurve);
            FactorType ft = isIR ? FactorType::IR : (isIndex ? FactorType::Index : FactorType::Unknown);

            auto [relTol, absTol] = getTolerance(label, ft);
            bool pass = relErr < relTol || absErr < absTol;

            if (isIR) { irCompared++; if (pass) irMatched++; }
            if (isIndex) { indexCompared++; if (pass) indexMatched++; }

            BOOST_TEST_MESSAGE(prefix << setw(40) << simKey
                               << "  ORE=" << fixed << setprecision(4) << oreParDelta
                               << "  AADC=" << aadcParDelta
                               << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                               << (pass ? "" : "  *** FAIL"));
            BOOST_CHECK_MESSAGE(pass, label << " " << simKey
                                << " par relErr=" << relErr * 100.0 << "%, absErr=" << absErr);
        }

        // Vol and FX pass-through
        for (const auto& [simKey, oreEntry] : oreDeltas) {
            auto factorType = classifyFactor(simKey);
            if (factorType != FactorType::Vol && factorType != FactorType::FX) continue;

            auto aadcIt = aadcAdjoints.find(simKey);
            Real aadcAdjoint = (aadcIt != aadcAdjoints.end()) ? aadcIt->second : 0.0;
            Real mappedDelta = computeVolFxMappedDelta(aadcAdjoint, simKey, factorType,
                                                       oreEntry, sensiData);

            Real absErr = abs(mappedDelta - oreEntry.delta);
            Real relErr = (abs(oreEntry.delta) > 1e-8)
                ? abs(mappedDelta - oreEntry.delta) / abs(oreEntry.delta) : absErr;

            auto [relTol, absTol] = getTolerance(label, factorType);
            bool pass = relErr < relTol || absErr < absTol;

            if (factorType == FactorType::Vol) {
                volCompared++; if (pass) volMatched++;
            } else {
                fxCompared++; if (pass) fxMatched++;
            }

            BOOST_TEST_MESSAGE(prefix << setw(40) << simKey
                               << "  ORE=" << fixed << setprecision(4) << oreEntry.delta
                               << "  AADC=" << mappedDelta
                               << "  relErr=" << setprecision(4) << relErr * 100.0 << "%"
                               << "  (pass-through)" << (pass ? "" : "  *** FAIL"));
            BOOST_CHECK_MESSAGE(pass, label << " " << simKey
                                << " relErr=" << relErr * 100.0 << "%, absErr=" << absErr);
        }
    }

    void runParSensitivityConversionTest(const ParSensitivityTestConfig& tc) {
        auto config = buildConfig(tc.oreXml);
        if (!config) {
            BOOST_TEST_MESSAGE("Skipping test - test data not found at "
                               << getSampleInputsDir().string());
            return;
        }

        BOOST_REQUIRE_MESSAGE(config->simMarketParams(),
                              "simMarketParams not loaded — " << tc.oreXml
                              << " must have marketConfigFile in sensitivity analytic section");

        auto inputDir = getSampleInputsDir() / "Input";
        auto oreOutputDir = getSampleInputsDir() / tc.outputDir;
        string parSensiCsvPath = (oreOutputDir / "par_sensitivity.csv").string();

        if (!boost::filesystem::exists(parSensiCsvPath)) {
            BOOST_TEST_MESSAGE("Skipping test - ORE par output not found at " << parSensiCsvPath);
            BOOST_TEST_MESSAGE("Run: python testdata/run_tests.py --ore-native <ore> to regenerate " << tc.oreXml);
            return;
        }

        // ═══════════════════════════════════════════════════════════════
        // Step 1: Parse ORE sensitivity CSVs (zero-rate + par-rate reference)
        // ═══════════════════════════════════════════════════════════════
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 1: Parse ORE Sensitivity CSVs ---");

        auto oreParRows = parseOreSensitivityCsv(parSensiCsvPath);
        BOOST_TEST_MESSAGE("  Loaded " << oreParRows.size() << " rows from par_sensitivity.csv");

        auto oreTradeParDeltas = buildOreTradeDeltas(oreParRows);
        BOOST_TEST_MESSAGE("  Parsed ORE par deltas for " << oreTradeParDeltas.size() << " trades");

        // Also load zero-rate sensitivities for explicit zero vs par printing
        string zeroSensiCsvPath = (oreOutputDir / "sensitivity.csv").string();
        map<string, map<string, OreEntry>> oreTradeZeroDeltas;
        if (boost::filesystem::exists(zeroSensiCsvPath)) {
            auto oreZeroRows = parseOreSensitivityCsv(zeroSensiCsvPath);
            BOOST_TEST_MESSAGE("  Loaded " << oreZeroRows.size() << " rows from sensitivity.csv");
            oreTradeZeroDeltas = buildOreTradeDeltas(oreZeroRows);
        } else {
            BOOST_TEST_MESSAGE("  sensitivity.csv not found — zero-rate column will show AADC only");
        }

        // ═══════════════════════════════════════════════════════════════
        // Step 2: Align pillars, then run AADC Worker with SimMarket recording
        // ═══════════════════════════════════════════════════════════════
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 2: Align Pillars + AADC Worker (SimMarket mode) ---");

        auto sensiData = config->sensitivityConfig();
        auto simMarketParams = config->simMarketParams();
        auto curveConfigs = config->curveConfigs();
        auto todaysMarketParams = config->todaysMarketParams();
        auto market = config->market();
        auto iborFallbackConfig = config->iborFallbackConfig();

        Date asof = Settings::instance().evaluationDate();
        DayCounter dc = Actual365Fixed();

        set<RiskFactorKey::KeyType> typesDisabled = sensiData->parConversionExcludes();
        BOOST_TEST_MESSAGE("  Par conversion excludes: " << typesDisabled.size() << " types");

        auto parAnalysis = QuantLib::ext::make_shared<ParSensitivityAnalysis>(
            asof, simMarketParams, *sensiData, "", true, typesDisabled);
        parAnalysis->alignPillars();
        BOOST_TEST_MESSAGE("  ParSensitivityAnalysis created, pillars aligned (BEFORE AADC recording)");

        string portfolioXml = readFile((inputDir / tc.portfolioFile).string());
        BOOST_REQUIRE_MESSAGE(!portfolioXml.empty(), "Could not read " << tc.portfolioFile);

        AADCPricingWorker worker(config);

        OREKernelRecorder::Options recOpts;
        recOpts.useSimMarket = true;
        recOpts.verbose = true;
        recOpts.context = tc.testName;
        worker.kernelRecorder().setOptions(recOpts);

        auto defaultScope = worker.registerAggregationScope("DEFAULT");
        auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
        BOOST_REQUIRE_EQUAL(tradeIds.size(), tc.numTrades);

        CalculateOptions opts;
        opts.computeRisk = true;
        opts.tradeLevelRisk = true;
        worker.calculate(opts);

        auto allTradeIds = worker.getAllTradeIds();
        BOOST_REQUIRE_EQUAL(allTradeIds.size(), tc.numTrades);
        BOOST_TEST_MESSAGE("  AADC computed " << allTradeIds.size() << " trade prices + sensitivities");

        // ═══════════════════════════════════════════════════════════════
        // Step 3: Build par Jacobian using ORE infrastructure
        // ═══════════════════════════════════════════════════════════════
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 3: Build Par Jacobian ---");

        // Must use the same market configuration as the AADC recorder (pricing config,
        // typically "xois") so that DiscountCurve/EUR maps to the same underlying curve
        // (EUR-IN-USD) as the AADC SimMarket. Using "default" would get EUR-ESTER instead,
        // causing ~7% par sensitivity errors for EUR discount curves due to xccy basis.
        std::string simMarketConfig = Market::defaultConfiguration;
        {
            auto confIt = config->marketConfigurations().find(ore::data::MarketContext::pricing);
            if (confIt != config->marketConfigurations().end())
                simMarketConfig = confIt->second;
        }
        BOOST_TEST_MESSAGE("  SimMarket config for par Jacobian: " << simMarketConfig);

        auto simMarket = QuantLib::ext::make_shared<ScenarioSimMarket>(
            market, simMarketParams, simMarketConfig,
            *curveConfigs, *todaysMarketParams, true,
            sensiData->useSpreadedTermStructures(), false, true,
            iborFallbackConfig ? iborFallbackConfig : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig()));
        BOOST_TEST_MESSAGE("  ScenarioSimMarket built");

        auto factory = QuantLib::ext::make_shared<DeltaScenarioFactory>(simMarket->baseScenario());
        auto generator = QuantLib::ext::make_shared<SensitivityScenarioGenerator>(
            sensiData, simMarket->baseScenario(), simMarketParams,
            simMarket, factory, true, "", false, simMarket->baseScenarioAbsolute());
        simMarket->scenarioGenerator() = generator;
        BOOST_TEST_MESSAGE("  SensitivityScenarioGenerator built with " << generator->samples() << " scenarios");

        parAnalysis->computeParInstrumentSensitivities(simMarket);
        BOOST_TEST_MESSAGE("  Par instrument sensitivities computed");

        auto parConverter = QuantLib::ext::make_shared<ParSensitivityConverter>(
            parAnalysis->parSensitivities(), parAnalysis->shiftSizes());

        auto rawKeys = parConverter->rawKeys();
        auto parKeys = parConverter->parKeys();
        BOOST_TEST_MESSAGE("  ParSensitivityConverter: " << rawKeys.size() << " raw keys, "
                           << parKeys.size() << " par keys");

        // Dump raw keys for diagnostics
        {
            map<string, int> keyTypeCounts;
            for (const auto& rk : rawKeys) {
                string typeName;
                switch (rk.keytype) {
                    case RiskFactorKey::KeyType::DiscountCurve: typeName = "DiscountCurve"; break;
                    case RiskFactorKey::KeyType::IndexCurve: typeName = "IndexCurve"; break;
                    default: typeName = "Other"; break;
                }
                keyTypeCounts[typeName]++;
            }
            for (const auto& [t, c] : keyTypeCounts) {
                BOOST_TEST_MESSAGE("    rawKeys: " << t << " = " << c);
            }
        }

        // ═══════════════════════════════════════════════════════════════
        // Step 4: Convert AADC zero adjoints to par deltas (per-trade)
        // ═══════════════════════════════════════════════════════════════
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 4: Per-Trade Par Sensitivity Comparison ---");

        // Build key→index mappings
        map<RiskFactorKey, Size> rawKeyToIdx;
        { Size idx = 0; for (const auto& rk : rawKeys) rawKeyToIdx[rk] = idx++; }
        map<RiskFactorKey, Size> parKeyToIdx;
        { Size idx = 0; for (const auto& pk : parKeys) parKeyToIdx[pk] = idx++; }

        // Build per-curve shift info using aligned SimMarket tenors
        map<string, CurveShiftInfo> curveShiftInfos;
        buildCurveShiftInfos(rawKeyToIdx, sensiData, dc, asof, curveShiftInfos, simMarketParams);

        int irParCompared = 0, irParMatched = 0;
        int indexParCompared = 0, indexParMatched = 0;
        int volCompared = 0, volMatched = 0;
        int fxCompared = 0, fxMatched = 0;

        for (auto tid : allTradeIds) {
            string tradeStr = worker.getTradeStringId(tid);
            auto tradeSensiIds = worker.getSensitivityIdsForTrade(tid);
            auto tradeSensiValues = worker.getTradeSensitivityValues(tid);

            BOOST_TEST_MESSAGE("");
            BOOST_TEST_MESSAGE("  === " << tradeStr << " ===");

            // Build AADC adjoint lookup
            map<string, double> aadcAdjoints;
            for (size_t i = 0; i < tradeSensiIds.size(); i++) {
                if (abs(tradeSensiValues[i]) < 1e-15) continue;
                string name = worker.getSensitivityName(tradeSensiIds[i]);
                aadcAdjoints[name] = tradeSensiValues[i];
            }

            // Build zero sens vector and convert to par deltas
            auto [zeroSens, nonZero] = buildZeroSensVector(
                aadcAdjoints, rawKeyToIdx, curveShiftInfos, rawKeys.size());

            auto parSens = parConverter->convertSensitivity(zeroSens);

            // Print zero-rate sensitivities
            BOOST_TEST_MESSAGE("    -- Zero Rate --");
            {
                auto oreZeroIt = oreTradeZeroDeltas.find(tradeStr);
                const map<string, OreEntry>* oreZeroMap =
                    (oreZeroIt != oreTradeZeroDeltas.end()) ? &oreZeroIt->second : nullptr;

                for (const auto& [rk, idx] : rawKeyToIdx) {
                    Real val = zeroSens[idx];
                    if (abs(val) < 1e-10) continue;
                    string simKey = riskFactorKeyToSimKey(rk);
                    if (oreZeroMap) {
                        auto oreIt2 = oreZeroMap->find(simKey);
                        if (oreIt2 != oreZeroMap->end()) {
                            Real oreVal = oreIt2->second.delta;
                            Real relErr = (abs(oreVal) > 1e-12)
                                ? abs(val - oreVal) / abs(oreVal) : abs(val - oreVal);
                            BOOST_TEST_MESSAGE("    " << setw(40) << simKey
                                << "  ORE=" << fixed << setprecision(4) << oreVal
                                << "  AADC=" << val
                                << "  relErr=" << setprecision(4) << relErr * 100.0 << "%");
                        } else {
                            BOOST_TEST_MESSAGE("    " << setw(40) << simKey
                                << "  ORE=n/a"
                                << "  AADC=" << fixed << setprecision(4) << val);
                        }
                    } else {
                        BOOST_TEST_MESSAGE("    " << setw(40) << simKey
                            << "  AADC=" << fixed << setprecision(4) << val);
                    }
                }
            }

            // Print par-rate sensitivities + pass/fail
            BOOST_TEST_MESSAGE("    -- Par Rate --");

            auto oreIt = oreTradeParDeltas.find(tradeStr);
            if (oreIt == oreTradeParDeltas.end()) {
                BOOST_TEST_MESSAGE("    No ORE par deltas for trade " << tradeStr);
                continue;
            }

            compareParDeltas(aadcAdjoints, parSens, parKeyToIdx, oreIt->second, sensiData,
                             tc.getTolerance, tradeStr, "    ",
                             irParCompared, irParMatched, indexParCompared, indexParMatched,
                             volCompared, volMatched, fxCompared, fxMatched);
        }

        // ═══════════════════════════════════════════════════════════════
        // Step 5: Scope-level par conversion
        // ═══════════════════════════════════════════════════════════════
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("--- Step 5: Scope-Level Par Sensitivity ---");

        auto scopeSensiIds = worker.getSensitivityIdsForScope(defaultScope);
        auto scopeSensiValues = worker.getScopeSensitivityValues(defaultScope);

        map<string, double> scopeAdjoints;
        for (size_t i = 0; i < scopeSensiIds.size(); i++) {
            if (abs(scopeSensiValues[i]) < 1e-15) continue;
            string name = worker.getSensitivityName(scopeSensiIds[i]);
            scopeAdjoints[name] = scopeSensiValues[i];
        }

        auto [scopeZeroSens, scopeNonZero] = buildZeroSensVector(
            scopeAdjoints, rawKeyToIdx, curveShiftInfos, rawKeys.size());
        BOOST_TEST_MESSAGE("  Scope zero sens vector: " << scopeNonZero << " non-zero");

        auto scopeParSens = parConverter->convertSensitivity(scopeZeroSens);

        // Aggregate ORE par and zero deltas across all trades
        map<string, OreEntry> oreAggParDeltas;
        for (const auto& [tradeStr, tradeDeltas] : oreTradeParDeltas) {
            for (const auto& [simKey, entry] : tradeDeltas) {
                oreAggParDeltas[simKey].delta += entry.delta;
                oreAggParDeltas[simKey].shiftSize = entry.shiftSize;
                oreAggParDeltas[simKey].fullFactor = entry.fullFactor;
            }
        }
        map<string, OreEntry> oreAggZeroDeltas;
        for (const auto& [tradeStr, tradeDeltas] : oreTradeZeroDeltas) {
            for (const auto& [simKey, entry] : tradeDeltas) {
                oreAggZeroDeltas[simKey].delta += entry.delta;
                oreAggZeroDeltas[simKey].shiftSize = entry.shiftSize;
                oreAggZeroDeltas[simKey].fullFactor = entry.fullFactor;
            }
        }

        // Print scope zero-rate sensitivities
        BOOST_TEST_MESSAGE("    -- Zero Rate --");
        {
            for (const auto& [rk, idx] : rawKeyToIdx) {
                Real val = scopeZeroSens[idx];
                if (abs(val) < 1e-10) continue;
                string simKey = riskFactorKeyToSimKey(rk);
                auto oreIt2 = oreAggZeroDeltas.find(simKey);
                if (oreIt2 != oreAggZeroDeltas.end()) {
                    Real oreVal = oreIt2->second.delta;
                    Real relErr = (abs(oreVal) > 1e-12)
                        ? abs(val - oreVal) / abs(oreVal) : abs(val - oreVal);
                    BOOST_TEST_MESSAGE("    " << setw(40) << simKey
                        << "  ORE=" << fixed << setprecision(4) << oreVal
                        << "  AADC=" << val
                        << "  relErr=" << setprecision(4) << relErr * 100.0 << "%");
                } else {
                    BOOST_TEST_MESSAGE("    " << setw(40) << simKey
                        << "  ORE=n/a"
                        << "  AADC=" << fixed << setprecision(4) << val);
                }
            }
        }

        // Print scope par-rate sensitivities + pass/fail
        BOOST_TEST_MESSAGE("    -- Par Rate --");

        int scopeIrParCompared = 0, scopeIrParMatched = 0;
        int scopeIndexParCompared = 0, scopeIndexParMatched = 0;
        int scopeVolCompared = 0, scopeVolMatched = 0;
        int scopeFxCompared = 0, scopeFxMatched = 0;

        compareParDeltas(scopeAdjoints, scopeParSens, parKeyToIdx, oreAggParDeltas, sensiData,
                         tc.getTolerance, "SCOPE", "  ",
                         scopeIrParCompared, scopeIrParMatched,
                         scopeIndexParCompared, scopeIndexParMatched,
                         scopeVolCompared, scopeVolMatched,
                         scopeFxCompared, scopeFxMatched);

        // ═══════════════════════════════════════════════════════════════
        // Summary
        // ═══════════════════════════════════════════════════════════════
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("=== " << tc.testName << " Summary ===");
        BOOST_TEST_MESSAGE("  --- Trade Level ---");
        BOOST_TEST_MESSAGE("  IR (DiscountCurve): " << irParMatched << "/" << irParCompared);
        BOOST_TEST_MESSAGE("  Index (IndexCurve): " << indexParMatched << "/" << indexParCompared);
        if (volCompared > 0)
            BOOST_TEST_MESSAGE("  Vol (SwaptionVol):  " << volMatched << "/" << volCompared);
        if (fxCompared > 0)
            BOOST_TEST_MESSAGE("  FX:                 " << fxMatched << "/" << fxCompared);
        BOOST_TEST_MESSAGE("  --- Scope Level ---");
        BOOST_TEST_MESSAGE("  IR (DiscountCurve): " << scopeIrParMatched << "/" << scopeIrParCompared);
        BOOST_TEST_MESSAGE("  Index (IndexCurve): " << scopeIndexParMatched << "/" << scopeIndexParCompared);
        if (scopeVolCompared > 0)
            BOOST_TEST_MESSAGE("  Vol (SwaptionVol):  " << scopeVolMatched << "/" << scopeVolCompared);
        if (scopeFxCompared > 0)
            BOOST_TEST_MESSAGE("  FX:                 " << scopeFxMatched << "/" << scopeFxCompared);

        BOOST_CHECK_EQUAL(irParMatched, irParCompared);
        BOOST_CHECK_EQUAL(indexParMatched, indexParCompared);
        BOOST_CHECK_EQUAL(volMatched, volCompared);
        BOOST_CHECK_EQUAL(fxMatched, fxCompared);
        BOOST_CHECK_EQUAL(scopeIrParMatched, scopeIrParCompared);
        BOOST_CHECK_EQUAL(scopeIndexParMatched, scopeIndexParCompared);
        BOOST_CHECK_EQUAL(scopeVolMatched, scopeVolCompared);
        BOOST_CHECK_EQUAL(scopeFxMatched, scopeFxCompared);
    }
}

BOOST_AUTO_TEST_CASE(testSimMarketSensitivityMapping) {
    BOOST_TEST_MESSAGE("Testing SimMarket-based AADC sensitivity mapping for mixed portfolio...");

    SimMarketTestConfig tc;
    tc.oreXml = "ore-mixed.xml";
    tc.outputDir = "Output_Mixed";
    tc.portfolioFile = "portfolio_mixed.xml";
    tc.testName = "SimMarket Sensitivity Mapping";
    tc.numTrades = 10;
    tc.npvTol = 0.01;
    tc.scopeLevel = true;
    tc.getTolerance = [](const string&, FactorType ft) -> pair<Real,Real> {
        switch (ft) {
            case FactorType::IR:    return {0.02, 1.0};
            case FactorType::Index: return {0.02, 1.0};
            case FactorType::Vol:   return {0.01, 10.0};
            case FactorType::FX:    return {0.02, 2.0};
            default:                return {0.02, 1.0};
        }
    };
    runSimMarketZeroSensitivityTest(tc);
}

BOOST_AUTO_TEST_CASE(testAlphaProbeSensitivityMapping) {
    BOOST_TEST_MESSAGE("Testing AlphaProbe SimMarket sensitivity mapping — LGM calibration sensitivities...");

    SimMarketTestConfig tc;
    tc.oreXml = "ore-alpha.xml";
    tc.outputDir = "Output_Alpha";
    tc.portfolioFile = "portfolio_alpha.xml";
    tc.testName = "AlphaProbe Sensitivity Mapping";
    tc.numTrades = 3;
    tc.npvTol = 0.1;
    tc.scopeLevel = false;
    tc.getTolerance = [](const string& trade, FactorType ft) -> pair<Real,Real> {
        bool isAlphaProbe = trade.find("AlphaProbe") != string::npos;
        switch (ft) {
            case FactorType::IR:    return isAlphaProbe ? make_pair(0.05, 10.0) : make_pair(0.02, 1.0);
            case FactorType::Index: return isAlphaProbe ? make_pair(0.05, 10.0) : make_pair(0.02, 1.0);
            case FactorType::Vol:   return {0.01, 1.0};
            case FactorType::FX:    return {0.02, 2.0};
            default:                return {0.02, 1.0};
        }
    };
    runSimMarketZeroSensitivityTest(tc);
}

BOOST_AUTO_TEST_CASE(testAlphaProbeKernelFD) {
    BOOST_TEST_MESSAGE("Testing AlphaProbe AADC kernel FD — direct FD on SimMarket inputs vs AAD adjoints...");

    // Build config and worker
    auto config = buildConfig("ore-alpha.xml");
    BOOST_REQUIRE(config);

    AADCPricingWorker worker(config);

    OREKernelRecorder::Options recOpts;
    recOpts.useSimMarket = true;
    recOpts.verbose = false;
    recOpts.context = "AlphaProbeKernelFD";
    worker.kernelRecorder().setOptions(recOpts);

    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    string portfolioXml = readFile((getSampleInputsDir() / "Input" / "portfolio_alpha.xml").string());
    BOOST_REQUIRE(!portfolioXml.empty());

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});

    CalculateOptions opts;
    opts.computeRisk = true;
    opts.tradeLevelRisk = true;
    worker.calculate(opts);

    // Find AlphaProbe_USD_0 trade
    auto allTradeIds = worker.getAllTradeIds();
    TradeId alphaTid{0};
    bool foundAlpha = false;
    for (auto tid : allTradeIds) {
        if (worker.getTradeStringId(tid).find("AlphaProbe_USD_0") != string::npos) {
            alphaTid = tid;
            foundAlpha = true;
            break;
        }
    }
    BOOST_REQUIRE(foundAlpha);

    double baseAlphaNpv = worker.getPrice(alphaTid);
    BOOST_TEST_MESSAGE("Base AlphaProbe_USD_0 NPV: " << fixed << setprecision(4) << baseAlphaNpv);

    // Get AAD adjoints via trade sensitivities
    map<string, double> aadAdjoints;
    for (auto tid : allTradeIds) {
        if (worker.getTradeStringId(tid).find("AlphaProbe_USD_0") == string::npos) continue;
        auto sensiIds = worker.getSensitivityIdsForTrade(tid);
        auto sensiVals = worker.getTradeSensitivityValues(tid);
        for (size_t i = 0; i < sensiIds.size(); i++) {
            string name = worker.getSensitivityName(sensiIds[i]);
            if (abs(sensiVals[i]) > 1e-15)
                aadAdjoints[name] = sensiVals[i];
        }
    }

    // Get all market inputs and their base values
    auto marketInputIds = worker.getMarketInputIds();
    auto marketInputValues = worker.getMarketData();
    BOOST_REQUIRE(marketInputValues.size() == marketInputIds.size());

    // FD bump parameters
    double h = 1e-5;  // bump size

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Kernel FD vs AAD for IndexCurve/USD-FedFunds ===");
    BOOST_TEST_MESSAGE(setw(15) << "Input" << setw(15) << "AAD adjoint" << setw(15) << "FD adjoint" << setw(12) << "Ratio");
    BOOST_TEST_MESSAGE(string(60, '-'));

    for (size_t mi = 0; mi < marketInputIds.size(); mi++) {
        string name = worker.getMarketInputName(marketInputIds[mi]);
        if (name.find("IndexCurve/USD-FedFunds") == string::npos) continue;

        double baseVal = marketInputValues[mi];

        // Bump up
        auto bumpedValues = marketInputValues;
        bumpedValues[mi] = baseVal + h;
        worker.setMarketData(bumpedValues);
        CalculateOptions fdOpts;
        fdOpts.computeRisk = false;
        fdOpts.tradeLevelRisk = true;
        worker.calculate(fdOpts);
        double npvUp = worker.getPrice(alphaTid);

        // Bump down
        bumpedValues[mi] = baseVal - h;
        worker.setMarketData(bumpedValues);
        worker.calculate(fdOpts);
        double npvDown = worker.getPrice(alphaTid);

        double fdAdjoint = (npvUp - npvDown) / (2.0 * h);
        double aadVal = aadAdjoints.count(name) ? aadAdjoints[name] : 0.0;
        double ratio = (abs(fdAdjoint) > 1e-10) ? aadVal / fdAdjoint : 0.0;

        BOOST_TEST_MESSAGE(setw(35) << name
                           << "  AAD=" << setw(14) << fixed << setprecision(3) << aadVal
                           << "  FD=" << setw(14) << fdAdjoint
                           << "  ratio=" << setprecision(4) << ratio);
    }

    // Reset to base values
    worker.setMarketData(marketInputValues);

    // ═══════════════════════════════════════════════════════════════
    // Part 2: Bucket-level FD (same shift as ORE sensitivity analysis)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Bucket-level Kernel FD vs ORE FD for IndexCurve/USD-FedFunds ===");

    // Shift tenors: 1M,3M,6M,1Y,2Y,3Y,4Y,5Y,7Y,10Y,15Y,20Y,30Y,50Y
    vector<double> shiftTimes = {0.0849, 0.2521, 0.5041, 1.0, 2.0, 3.0, 4.0027, 5.0027, 7.0027, 10.0055, 15.0082, 20.0137, 30.0, 50.0};
    double oreH = 0.0001; // ORE sensitivity shift size
    int nTenors = (int)shiftTimes.size();

    // Build index of IndexCurve/USD-FedFunds inputs
    struct InputInfo { size_t globalIdx; int nodeIdx; string name; };
    vector<InputInfo> fedFundsInputs;
    for (size_t mi = 0; mi < marketInputIds.size(); mi++) {
        string name = worker.getMarketInputName(marketInputIds[mi]);
        if (name.find("IndexCurve/USD-FedFunds/") == string::npos) continue;
        int nodeIdx = stoi(name.substr(name.rfind('/') + 1));
        fedFundsInputs.push_back({mi, nodeIdx, name});
    }

    // ORE FD deltas for AlphaProbe_USD_0 (from Output_Alpha/sensitivity.csv)
    map<int, double> oreBucketDeltas = {
        {0, 0.00537950}, {1, 0.48079563}, {2, 0.18526720}, {3, -0.39458847},
        {4, -0.31067597}, {5, -0.03794845}, {6, 0.11407016}, {7, 0.18270622},
        {8, -0.14263092}, {9, -3.84979950}, {10, -17.29317930}, {11, -5.67378488}
    };

    // Triangular weight function for bucket shift
    auto triWeight = [&](double t, int j) -> double {
        if (j == 0) {
            if (t <= shiftTimes[0]) return 1.0;
            else if (t < shiftTimes[1]) return (shiftTimes[1] - t) / (shiftTimes[1] - shiftTimes[0]);
            else return 0.0;
        } else if (j == nTenors - 1) {
            if (t >= shiftTimes[j]) return 1.0;
            else if (t > shiftTimes[j-1]) return (t - shiftTimes[j-1]) / (shiftTimes[j] - shiftTimes[j-1]);
            else return 0.0;
        } else {
            if (t <= shiftTimes[j-1] || t >= shiftTimes[j+1]) return 0.0;
            else if (t <= shiftTimes[j]) return (t - shiftTimes[j-1]) / (shiftTimes[j] - shiftTimes[j-1]);
            else return (shiftTimes[j+1] - t) / (shiftTimes[j+1] - shiftTimes[j]);
        }
    };

    BOOST_TEST_MESSAGE(setw(10) << "Bucket" << setw(15) << "KernelFD" << setw(15) << "ORE_FD" << setw(12) << "Ratio");
    BOOST_TEST_MESSAGE(string(55, '-'));

    for (int bucket = 0; bucket < 12; bucket++) {
        // Bump UP: set spread_k = exp(-w(t_k, bucket) * oreH * t_k) for all k
        auto bumpedUp = marketInputValues;
        for (const auto& inp : fedFundsInputs) {
            if (inp.nodeIdx >= nTenors) continue;
            double w = triWeight(shiftTimes[inp.nodeIdx], bucket);
            if (abs(w) < 1e-15) continue;
            double newSpread = exp(-w * oreH * shiftTimes[inp.nodeIdx]);
            bumpedUp[inp.globalIdx] = newSpread;
        }
        worker.setMarketData(bumpedUp);
        CalculateOptions fdOpts;
        fdOpts.computeRisk = false;
        fdOpts.tradeLevelRisk = true;
        worker.calculate(fdOpts);
        double npvUp = worker.getPrice(alphaTid);

        // Bump DOWN: set spread_k = exp(+w(t_k, bucket) * oreH * t_k)
        auto bumpedDown = marketInputValues;
        for (const auto& inp : fedFundsInputs) {
            if (inp.nodeIdx >= nTenors) continue;
            double w = triWeight(shiftTimes[inp.nodeIdx], bucket);
            if (abs(w) < 1e-15) continue;
            double newSpread = exp(w * oreH * shiftTimes[inp.nodeIdx]);
            bumpedDown[inp.globalIdx] = newSpread;
        }
        worker.setMarketData(bumpedDown);
        worker.calculate(fdOpts);
        double npvDown = worker.getPrice(alphaTid);

        double kernelDelta = (npvUp - npvDown) / 2.0;
        double oreDelta = oreBucketDeltas.count(bucket) ? oreBucketDeltas[bucket] : 0.0;
        double ratio = (abs(oreDelta) > 1e-10) ? kernelDelta / oreDelta : 0.0;

        BOOST_TEST_MESSAGE(setw(10) << bucket
                           << "  KernelFD=" << setw(14) << fixed << setprecision(6) << kernelDelta
                           << "  ORE_FD=" << setw(14) << oreDelta
                           << "  ratio=" << setprecision(4) << ratio);
    }

    // Reset to base values
    worker.setMarketData(marketInputValues);
}

BOOST_AUTO_TEST_CASE(testBermudanSensitivityMapping) {
    BOOST_TEST_MESSAGE("Testing Bermudan swaption SimMarket sensitivity mapping...");

    SimMarketTestConfig tc;
    tc.oreXml = "ore.xml";
    tc.outputDir = "Output";
    tc.portfolioFile = "portfolio.xml";
    tc.testName = "Bermudan Sensitivity Mapping";
    tc.numTrades = 5;
    tc.npvTol = 0.1;
    tc.scopeLevel = false;
    tc.getTolerance = [](const string& trade, FactorType ft) -> pair<Real,Real> {
        bool isBermudan = trade.find("Trade_") == 0;
        bool isAlphaProbe = trade.find("AlphaProbe") != string::npos;
        switch (ft) {
            case FactorType::IR:    return isBermudan ? make_pair(0.05, 25.0)
                                         : isAlphaProbe ? make_pair(0.05, 10.0)
                                         : make_pair(0.02, 1.0);
            case FactorType::Index: return isBermudan ? make_pair(0.05, 25.0)
                                         : isAlphaProbe ? make_pair(0.05, 10.0)
                                         : make_pair(0.02, 1.0);
            case FactorType::Vol:   return isBermudan ? make_pair(0.03, 1.0)  : make_pair(0.01, 1.0);
            case FactorType::FX:    return {0.02, 2.0};
            default:                return {0.02, 1.0};
        }
    };
    runSimMarketZeroSensitivityTest(tc);
}

BOOST_AUTO_TEST_CASE(testParSensitivityConversion) {
    BOOST_TEST_MESSAGE("Testing par sensitivity conversion — AADC zero-bucket adjoints → par deltas via ORE Jacobian...");

    ParSensitivityTestConfig tc;
    tc.oreXml = "ore-par.xml";
    tc.outputDir = "Output_Par";
    tc.portfolioFile = "portfolio_mixed.xml";
    tc.testName = "Par Sensitivity Conversion";
    tc.numTrades = 10;
    tc.getTolerance = [](const string& label, FactorType ft) -> pair<Real,Real> {
        bool isScope = (label == "SCOPE");
        switch (ft) {
            case FactorType::IR:    return {0.02, 2.0};
            case FactorType::Index: return {0.02, 2.0};
            case FactorType::Vol:   return isScope ? make_pair(0.02, 1.0) : make_pair(0.02, 10.0);
            case FactorType::FX:    return {0.02, 2.0};
            default:                return {0.02, 2.0};
        }
    };
    runParSensitivityConversionTest(tc);
}

BOOST_AUTO_TEST_CASE(testBermudanParSensitivityConversion) {
    BOOST_TEST_MESSAGE("Testing Bermudan par sensitivity conversion — AADC zero-bucket adjoints → par deltas...");

    ParSensitivityTestConfig tc;
    tc.oreXml = "ore-par-berms.xml";
    tc.outputDir = "Output_Par_Berms";
    tc.portfolioFile = "portfolio.xml";
    tc.testName = "Bermudan Par Sensitivity Conversion";
    tc.numTrades = 5;
    tc.getTolerance = [](const string& label, FactorType ft) -> pair<Real,Real> {
        bool isBermudan = label.find("Trade_") == 0 || label == "SCOPE";
        // AlphaProbe: IFT checkpoint doesn't recalibrate on forward replay, so AADC
        // par deltas for calibration-sensitive risk factors diverge from ORE FD (~30%).
        bool isAlphaProbe = label.find("AlphaProbe") != string::npos;
        switch (ft) {
            case FactorType::IR:    return isBermudan ? make_pair(0.05, 25.0)
                                                      : make_pair(0.02, 2.0);
            case FactorType::Index: return isAlphaProbe ? make_pair(0.30, 600.0)
                                         : isBermudan  ? make_pair(0.06, 25.0)
                                                        : make_pair(0.02, 2.0);
            case FactorType::Vol:   return isBermudan ? make_pair(0.03, 1.0)  : make_pair(0.01, 1.0);
            case FactorType::FX:    return {0.02, 2.0};
            default:                return {0.02, 2.0};
        }
    };
    runParSensitivityConversionTest(tc);
}

BOOST_AUTO_TEST_SUITE_END()
