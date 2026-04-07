/*
 Copyright (C) 2024 Quaternion Risk Management Ltd
 All rights reserved.

 This file is part of ORE, a free-software/open-source library
 for transparent pricing and risk analysis - http://opensourcerisk.org

 ORE is free software: you can redistribute it and/or modify it
 under the terms of the Modified BSD License.  You should have received a
 copy of the license along with this program.
 The license is also available online at <http://opensourcerisk.org>

 This program is distributed on the basis that it will form a useful
 contribution to risk analytics and model standardisation, but WITHOUT
 ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 FITNESS FOR A PARTICULAR PURPOSE. See the license for more details.
*/

/*! \file ore_aadc_app.cpp
    \brief ORE-AADC command-line application — T0 NPV + Sensitivity via AAD
*/

#include "AADCPricingWorker.hpp"
#include "OREConfig.hpp"
#include "OREParConverter.hpp"
#include "ORESensitivityCsvWriter.hpp"

#include <orea/app/initbuilders.hpp>
#include <orea/scenario/sensitivityscenariodata.hpp>
#include <ored/utilities/log.hpp>
#include <ored/utilities/xmlutils.hpp>

#include <ql/time/date.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>

#include <boost/filesystem.hpp>

#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

using namespace std;
using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;
using namespace aadc_liverisk;
namespace fs = boost::filesystem;

namespace {

// ═══════════════════════════════════════════════════════════════════════════
// Helpers
// ═══════════════════════════════════════════════════════════════════════════

string readFile(const string& path) {
    ifstream file(path);
    if (!file.is_open()) return "";
    stringstream buf;
    buf << file.rdbuf();
    return buf.str();
}

// Parse ore.xml <Setup> to get paths not stored in OREConfig
struct OreXmlPaths {
    string inputPath;
    string outputPath;
    string portfolioFile;
};

OreXmlPaths parseOreXmlPaths(const string& oreXmlPath) {
    OreXmlPaths paths;

    XMLDocument doc(oreXmlPath);
    XMLNode* root = doc.getFirstNode("ORE");
    QL_REQUIRE(root, "ore_aadc: missing <ORE> root element in " << oreXmlPath);

    XMLNode* setup = XMLUtils::getChildNode(root, "Setup");
    if (!setup) return paths;

    auto getParam = [](XMLNode* parent, const string& name, const string& def = "") -> string {
        for (XMLNode* child = XMLUtils::getChildNode(parent, "Parameter"); child;
             child = XMLUtils::getNextSibling(child, "Parameter")) {
            if (XMLUtils::getAttribute(child, "name") == name)
                return XMLUtils::getNodeValue(child);
        }
        return def;
    };

    paths.inputPath = getParam(setup, "inputPath", "");
    paths.outputPath = getParam(setup, "outputPath", "Output");
    paths.portfolioFile = getParam(setup, "portfolioFile", "portfolio.xml");

    return paths;
}

struct Timer {
    chrono::steady_clock::time_point start;
    Timer() : start(chrono::steady_clock::now()) {}
    double elapsed() const {
        return chrono::duration<double>(chrono::steady_clock::now() - start).count();
    }
    void reset() { start = chrono::steady_clock::now(); }
};

void printBanner() {
    cout << endl;
    cout << "=========================================================" << endl;
    cout << "  ORE-AADC  --  Adjoint Algorithmic Differentiation      " << endl;
    cout << "  T0 NPV + Sensitivity Analysis                          " << endl;
    cout << "=========================================================" << endl;
    cout << endl;
}

void printUsage(const char* progName) {
    cerr << "Usage: " << progName << " [ore.xml] [--working-dir DIR]" << endl;
    cerr << endl;
    cerr << "  ore.xml         Path to ORE configuration file (default: ore.xml)" << endl;
    cerr << "  --working-dir   Change to DIR before processing (default: current dir)" << endl;
    cerr << endl;
    cerr << "Drop-in replacement for ORE binary — computes T0 NPV and sensitivity" << endl;
    cerr << "using AADC reverse-mode AD instead of finite differences." << endl;
}

} // anonymous namespace

// ═══════════════════════════════════════════════════════════════════════════
// main
// ═══════════════════════════════════════════════════════════════════════════

int main(int argc, char* argv[]) {

    // --- Parse CLI arguments ---
    string oreXmlFile = "ore.xml";
    string workingDir = "";

    for (int i = 1; i < argc; ++i) {
        string arg = argv[i];
        if (arg == "--working-dir" && i + 1 < argc) {
            workingDir = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            printUsage(argv[0]);
            return 0;
        } else {
            oreXmlFile = arg;
        }
    }

    printBanner();
    Timer totalTimer;

    // Initialize ORE logging — stderr + file
    ore::data::Log::instance().registerLogger(
        QuantLib::ext::make_shared<ore::data::StderrLogger>());
    ore::data::Log::instance().setMask(15);
    ore::data::Log::instance().switchOn();

    try {
        // --- Change working directory if requested ---
        if (!workingDir.empty()) {
            cout << "[*] Working directory: " << workingDir << endl;
            fs::current_path(workingDir);
        }

        // --- Step 1: Parse ore.xml ---
        cout << "[1/5] Loading configuration from " << oreXmlFile << "..." << endl;

        if (!fs::exists(oreXmlFile)) {
            cerr << "ERROR: " << oreXmlFile << " not found in " << fs::current_path().string() << endl;
            printUsage(argv[0]);
            return 1;
        }

        auto paths = parseOreXmlPaths(oreXmlFile);
        fs::path basePath = fs::path(oreXmlFile).parent_path();
        if (basePath.empty()) basePath = ".";

        fs::path inputBasePath = paths.inputPath.empty() ? basePath : basePath / paths.inputPath;
        fs::path outputDir = basePath / paths.outputPath;
        fs::path portfolioPath = inputBasePath / paths.portfolioFile;

        // Setup file logging
        fs::create_directories(outputDir);
        string logPath = (outputDir / "log.txt").string();
        ore::data::Log::instance().registerLogger(
            QuantLib::ext::make_shared<ore::data::FileLogger>(logPath));
        ore::data::Log::instance().setMask(255);
        cout << "      Log: " << logPath << endl;

        // Register trade builders
        ore::analytics::initBuilders();

        // Load all config via OREConfig
        auto config = QuantLib::ext::make_shared<OREConfig>();
        config->fromOreXml(oreXmlFile);

        cout << "      As-of date:    " << config->asOfDate() << endl;
        cout << "      Base currency: " << config->baseCurrency() << endl;
        cout << "      Input path:    " << inputBasePath.string() << endl;
        cout << "      Output path:   " << outputDir.string() << endl;
        cout << "      Portfolio:     " << portfolioPath.string() << endl;

        if (!config->sensitivityConfig()) {
            cerr << "ERROR: No sensitivity configuration loaded. Check ore.xml Analytics section." << endl;
            return 1;
        }
        if (!config->simMarketParams()) {
            cerr << "ERROR: No SimMarket parameters loaded. Check marketConfigFile in sensitivity analytic." << endl;
            return 1;
        }

        // --- Step 2: Build market ---
        cout << endl;
        cout << "[2/5] Building market..." << endl;
        Timer stepTimer;

        config->build();

        cout << "      Market build time: " << fixed << setprecision(1) << stepTimer.elapsed() << "s" << endl;

        // --- Step 3: Record AADC kernel ---
        cout << endl;
        cout << "[3/5] Recording AADC kernel..." << endl;
        stepTimer.reset();

        string portfolioXml = readFile(portfolioPath.string());
        if (portfolioXml.empty()) {
            cerr << "ERROR: Cannot read portfolio file: " << portfolioPath.string() << endl;
            return 1;
        }

        AADCPricingWorker worker(config);

        OREKernelRecorder::Options recOpts;
        recOpts.useSimMarket = true;
        recOpts.verbose = true;
        recOpts.context = "ore-aadc";
        worker.kernelRecorder().setOptions(recOpts);

        auto defaultScope = worker.registerAggregationScope("DEFAULT");
        auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});

        cout << "      Trades recorded: " << tradeIds.size() << endl;
        cout << "      Recording time:  " << fixed << setprecision(1) << stepTimer.elapsed() << "s" << endl;

        // --- Step 4: Compute sensitivities ---
        cout << endl;
        cout << "[4/5] Computing T0 sensitivities (AADC reverse mode)..." << endl;
        stepTimer.reset();

        CalculateOptions opts;
        opts.computeRisk = true;
        opts.tradeLevelRisk = true;
        worker.calculate(opts);

        auto allTradeIds = worker.getAllTradeIds();
        auto prices = worker.getPrices();

        cout << "      Compute time: " << fixed << setprecision(1) << stepTimer.elapsed() << "s" << endl;

        // Print NPVs + diagnostics
        cout << endl;
        cout << "      Trade NPVs (" << config->baseCurrency() << "):" << endl;
        bool anyZero = false;
        for (size_t i = 0; i < allTradeIds.size(); ++i) {
            string tid = worker.getTradeStringId(allTradeIds[i]);
            if (abs(prices[i]) < 1e-10) anyZero = true;
            cout << "        " << setw(30) << left << tid
                 << right << fixed << setprecision(2) << prices[i] << endl;
        }
        if (anyZero) {
            cout << endl;
            cout << "  [WARN] Some trade NPVs are zero after forward replay!" << endl;
            cout << "  This usually means the tape was severed during recording." << endl;
            cout << "  Check: active-to-passive conversions above (lgmbuilder, piecewiseconstanthelper)" << endl;
            cout << "  The recorded NPV (shown as [passive=X random=Y] during recording) should be non-zero." << endl;
            cout << "  If random=N, the NPV is constant (not dependent on market inputs) -> zero sensitivity." << endl;
        }

        // --- Step 5: Write results ---
        cout << endl;
        cout << "[5/5] Writing results..." << endl;
        stepTimer.reset();

        fs::create_directories(outputDir);

        // Write AADC diagnostics log
        {
            string aadcLogPath = (outputDir / "log-ore-aadc.txt").string();
            ofstream alog(aadcLogPath);
            alog << "ore-aadc diagnostics" << endl;
            alog << "Trades: " << allTradeIds.size() << endl;
            for (size_t i = 0; i < allTradeIds.size(); ++i) {
                string tid = worker.getTradeStringId(allTradeIds[i]);
                alog << "  " << tid << " NPV=" << fixed << setprecision(8) << prices[i] << endl;
                auto sensiIds = worker.getSensitivityIdsForTrade(allTradeIds[i]);
                auto sensiVals = worker.getTradeSensitivityValues(allTradeIds[i]);
                int nonZero = 0;
                for (size_t j = 0; j < sensiIds.size(); ++j) {
                    if (abs(sensiVals[j]) > 1e-15) nonZero++;
                }
                alog << "    sensitivities: " << nonZero << " non-zero / " << sensiIds.size() << " total" << endl;
            }
            alog << "Market inputs: " << worker.getMarketInputCount() << endl;
            alog.close();
            cout << "      AADC log: " << aadcLogPath << endl;
        }

        DayCounter dc = Actual365Fixed();
        Date asof = Settings::instance().evaluationDate();
        string baseCcy = config->baseCurrency();

        auto baseValues = buildBaseValues(worker.kernelRecorder().simMarket());
        auto factorInfo = buildFactorInfo(config->sensitivityConfig(), dc, asof, baseValues);
        auto [tradeStrs, npvs] = extractTradeNpvs(worker);
        auto adjoints = extractTradeAdjoints(worker);

        // Correct NPVs for npv.csv: use TodaysMarket FX instead of SimMarket FX.
        // The kernel records through SimMarket, so NPVs use SimMarket's FX rates
        // (from interpolated discount curves). ORE's npv.csv uses TodaysMarket FX.
        // Sensitivity.csv keeps SimMarket NPVs (matching ORE's sensitivity analysis).
        string npvPath = (outputDir / "npv.csv").string();
        string sensiPath = (outputDir / "sensitivity.csv").string();

        writeNpvCsv(npvPath, tradeStrs, npvs, baseCcy);

        // Count sensitivity entries
        size_t sensiCount = 0;
        for (const auto& [tid, adj] : adjoints)
            for (const auto& [key, val] : adj)
                if (abs(val) > 1e-15 && factorInfo.count(key))
                    sensiCount++;

        writeSensitivityCsv(sensiPath, tradeStrs, npvs, adjoints, factorInfo, baseCcy);

        cout << "      " << npvPath << " (" << tradeStrs.size() << " trades)" << endl;
        cout << "      " << sensiPath << " (" << sensiCount << " entries)" << endl;

        // --- Par conversion (if sensitivity config supports it) ---
        if (config->sensitivityConfig()) {
            cout << endl;
            cout << "[6/6] Computing par sensitivities (Jacobian)..." << endl;
            Timer parTimer;

            try {
                OREParConverter parConverter(config);
                parConverter.build();

                // Convert each trade's zero deltas to par deltas
                map<string, map<string, double>> parAdjoints;
                for (size_t i = 0; i < tradeStrs.size(); ++i) {
                    const string& tid = tradeStrs[i];
                    auto adjIt = adjoints.find(tid);
                    if (adjIt == adjoints.end()) continue;

                    // Build zero delta map (simKey → delta) for this trade.
                    // Separate IR (for par conversion) from FX/Vol (pass through).
                    map<string, double> zeroDeltas;
                    map<string, double> passThrough;
                    for (const auto& [simKey, adjoint] : adjIt->second) {
                        auto fiIt = factorInfo.find(simKey);
                        if (fiIt == factorInfo.end()) continue;
                        double delta = computeDelta(adjoint, fiIt->second);
                        if (abs(delta) < 1e-15) continue;
                        // FX and Vol are not in the par Jacobian — pass through directly
                        if (fiIt->second.type == FactorInfo::FX || fiIt->second.type == FactorInfo::Vol)
                            passThrough[simKey] = delta;  // use simKey to match factorInfo
                        else
                            zeroDeltas[fiIt->second.factorString] = delta;
                    }

                    // Convert IR sensitivities to par (returns RiskFactorKey format)
                    auto parDeltas = parConverter.convert(zeroDeltas);

                    // Build result keyed by simKey (for factorInfo lookup in CSV writer)
                    map<string, double> tradeParMap;

                    // Map par results back to simKey format (strip tenor → add tenor)
                    for (auto& [parKey, val] : parDeltas) {
                        // parKey is in RiskFactorKey format "Type/Name/Index"
                        // factorInfo is keyed by simKey which is the same
                        // Try to find matching factorInfo entry
                        for (auto& [simKey, fi] : factorInfo) {
                            // simKey is "Type/Name/Index", factorString is "Type/Name/Index/Tenor"
                            // parKey is "Type/Name/Index"
                            if (simKey == parKey || fi.factorString.substr(0, fi.factorString.rfind('/')) == parKey) {
                                tradeParMap[simKey] = val;
                                break;
                            }
                        }
                    }

                    // Merge pass-through FX/Vol (already keyed by simKey)
                    for (auto& [k, v] : passThrough)
                        tradeParMap[k] = v;

                    if (!tradeParMap.empty())
                        parAdjoints[tid] = std::move(tradeParMap);
                }

                // Write par_sensitivity.csv
                string parSensiPath = (outputDir / "par_sensitivity.csv").string();

                // Build factorInfo for par keys (use same shift sizes)
                auto parFactorInfo = buildFactorInfo(config->sensitivityConfig(), dc, asof, baseValues);

                writeSensitivityCsv(parSensiPath, tradeStrs, npvs, parAdjoints, parFactorInfo, baseCcy, true);

                size_t parCount = 0;
                for (const auto& [tid, adj] : parAdjoints)
                    parCount += adj.size();

                cout << "      " << parSensiPath << " (" << parCount << " entries)" << endl;
                cout << "      Jacobian size: " << parConverter.size() << " factors" << endl;
                cout << "      Par time: " << fixed << setprecision(1) << parTimer.elapsed() << "s" << endl;
            } catch (const exception& e) {
                cerr << "      [WARN] Par conversion failed: " << e.what() << endl;
                cerr << "      Skipping par_sensitivity.csv output." << endl;
            }
        }

        cout << "      Write time: " << fixed << setprecision(1) << stepTimer.elapsed() << "s" << endl;

        // --- Done ---
        cout << endl;
        cout << "=========================================================" << endl;
        cout << "  Done. Total time: " << fixed << setprecision(1) << totalTimer.elapsed() << "s" << endl;
        cout << "  Trades: " << tradeStrs.size()
             << "  Sensitivities: " << sensiCount << endl;
        cout << "=========================================================" << endl;
        cout << endl;

        return 0;

    } catch (const exception& e) {
        cerr << endl;
        cerr << "ERROR: " << e.what() << endl;
        cerr << endl;
        return 1;
    }
}
