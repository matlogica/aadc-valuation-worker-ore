/*
 * xVA AADC POC Test
 *
 * Records the full ORE xVA pipeline (TodaysMarket → CAM calibration → SimMarket →
 * ValuationEngine::buildCube → PostProcess → CVA/DVA) inside a single AADC kernel.
 * Replays with Sobol random numbers to compute CVA and dCVA/dMarket sensitivities.
 *
 * Key properties:
 * - AADCLoader marks market quotes as AADC inputs automatically during TodaysMarket build
 * - AADC captures random number generation during recording
 * - std::max(idouble, 0.0) uses iIf (native tape op) — correct on all replay paths
 * - Classic ValuationEngine::buildCube() with 1 sample — standard ORE simulation
 */

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "OREConfig.hpp"
#include <orea/app/initbuilders.hpp>
#include <ored/marketdata/todaysmarket.hpp>

// ORE xVA pipeline components
#include <orea/scenario/scenariogeneratorbuilder.hpp>
#include <orea/scenario/scenariosimmarket.hpp>
#include <orea/scenario/scenariosimmarketparameters.hpp>
#include <orea/scenario/scenariogeneratordata.hpp>
#include <orea/scenario/simplescenariofactory.hpp>
#include <orea/scenario/aggregationscenariodata.hpp>
#include <orea/engine/valuationengine.hpp>
#include <orea/engine/valuationcalculator.hpp>
#include <orea/cube/inmemorycube.hpp>
#include <orea/cube/cubeinterpretation.hpp>
#include <orea/aggregation/postprocess.hpp>

// ORE model/portfolio
#include <ored/model/crossassetmodelbuilder.hpp>
#include <ored/model/crossassetmodeldata.hpp>
#include <ored/portfolio/portfolio.hpp>
#include <ored/portfolio/enginefactory.hpp>
#include <ored/portfolio/nettingsetmanager.hpp>
#include <ored/utilities/xmlutils.hpp>

// AADC
#include <ql/AADCTask.hpp>
#include <aadc/aadc.h>
#include <aadc/computeblocks/KernelRunner.hpp>

// QuantLib
#include <ql/math/randomnumbers/sobolrsg.hpp>
#include <ql/math/distributions/normaldistribution.hpp>
#include <ql/settings.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>

#include <iostream>
#include <iomanip>
#include <sstream>
#include <chrono>

using namespace std;
using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;
using namespace aadc;

BOOST_AUTO_TEST_SUITE(XvaAadcSuite)

namespace {

boost::filesystem::path getSampleInputsDir() {
    boost::filesystem::path testPath(__FILE__);
    return testPath.parent_path().parent_path().parent_path().parent_path() / "T0Berms";
}

QuantLib::ext::shared_ptr<OREConfig> buildConfig(const string& oreXmlName = "ore-xva.xml") {
    auto dir = getSampleInputsDir();
    string oreXmlPath = (dir / oreXmlName).string();

    if (!boost::filesystem::exists(oreXmlPath)) {
        BOOST_TEST_MESSAGE("Config file not found: " << oreXmlPath);
        return nullptr;
    }

    try {
        ore::analytics::initBuilders();
    } catch (const std::exception&) {}

    auto config = QuantLib::ext::make_shared<OREConfig>();
    config->fromOreXml(oreXmlPath);
    config->build();
    return config;
}

} // anonymous namespace

BOOST_AUTO_TEST_CASE(testXvaCvaRecording) {
    auto config = buildConfig();
    BOOST_REQUIRE(config);

    auto dir = getSampleInputsDir();
    auto inputDir = dir / "Input";

    // ========== 1. Load xVA-specific configuration ==========
    string simConfigFile = (inputDir / "simulation_xva_poc.xml").string();

    auto sgd = QuantLib::ext::make_shared<ScenarioGeneratorData>();
    sgd->fromFile(simConfigFile);

    auto camData = QuantLib::ext::make_shared<CrossAssetModelData>();
    camData->fromFile(simConfigFile);

    auto simMarketParams = QuantLib::ext::make_shared<ScenarioSimMarketParameters>();
    simMarketParams->fromFile(simConfigFile);

    auto nettingSetMgr = QuantLib::ext::make_shared<NettingSetManager>();
    nettingSetMgr->fromFile((inputDir / "netting.xml").string());

    // Load portfolio
    auto portfolio = QuantLib::ext::make_shared<Portfolio>();
    portfolio->fromFile((inputDir / "portfolio_xva_poc.xml").string());
    BOOST_TEST_MESSAGE("Portfolio size: " << portfolio->size());

    // Save original sample count and set to 1 for recording
    Size numOriginalSamples = sgd->samples();
    long seed = sgd->seed();
    auto sobolDir = sgd->directionIntegers();
    BOOST_TEST_MESSAGE("Original samples: " << numOriginalSamples << ", seed: " << seed);

    // Market configurations
    string simConfig = Market::defaultConfiguration;
    auto confIt = config->marketConfigurations().find(MarketContext::pricing);
    if (confIt != config->marketConfigurations().end())
        simConfig = confIt->second;
    BOOST_TEST_MESSAGE("SimMarket configuration: " << simConfig);

    // ========== 2. Start AADC recording ==========
    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskT0Pricing;
    registry.markIRQuotes = true;  // Include IR quotes as AADC inputs for xVA sensitivity chain

    sgd->samples() = 1;  // record single MC path

    auto aadc_func = make_shared<AADCFunctions<mmType>>();
    aadc_func->startRecording();

    auto recordingStart = chrono::steady_clock::now();

    // ========== 3. Build market INSIDE recording ==========
    // Fresh TodaysMarket — lazy curves built on tape via AADCLoader
    config->resetMarketForRecording();
    auto market = config->market();

    BOOST_TEST_MESSAGE("Market built inside recording");

    // ========== 4. Build CrossAssetModel + calibrate (on tape via IFT) ==========
    string lgmCalibConfig = "inccy";
    string fxCalibConfig = Market::defaultConfiguration;
    string eqCalibConfig = Market::defaultConfiguration;

    CrossAssetModelBuilder camBuilder(
        market, camData,
        lgmCalibConfig,   // IR calibration
        fxCalibConfig,    // FX calibration
        eqCalibConfig,    // EQ calibration
        Market::defaultConfiguration,  // INF calibration
        Market::defaultConfiguration,  // CR calibration
        simConfig,         // final model config
        false,             // dontCalibrate
        true);             // continueOnError

    auto model = *camBuilder.model();
    BOOST_TEST_MESSAGE("CrossAssetModel built and calibrated");

    // ========== 5. Build ScenarioSimMarket + ScenarioGenerator ==========
    auto fixingManager = QuantLib::ext::make_shared<FixingManager>(config->asOfDate());
    auto simMarket = QuantLib::ext::make_shared<ScenarioSimMarket>(
        market, simMarketParams, fixingManager,
        simConfig,
        *config->curveConfigs(),
        *config->todaysMarketParams(),
        true,   // continueOnError
        false,  // useSpreadedTermStructure
        true,   // cacheSimData
        true,   // allowPartialScenarios
        config->iborFallbackConfig());

    auto grid = sgd->getGrid();
    BOOST_TEST_MESSAGE("Simulation grid: " << grid->valuationDates().size() << " dates");

    ScenarioGeneratorBuilder sgb(sgd);
    auto sf = QuantLib::ext::make_shared<SimpleScenarioFactory>(true);
    auto scenarioGenerator = sgb.build(
        model, sf, simMarketParams,
        config->asOfDate(), market, simConfig,
        QuantLib::ext::make_shared<MultiPathGeneratorFactory>());

    simMarket->scenarioGenerator() = scenarioGenerator;
    BOOST_TEST_MESSAGE("ScenarioSimMarket and ScenarioGenerator built");

    // ========== 6. Build portfolio linked to SimMarket ==========
    auto edCopy = QuantLib::ext::make_shared<EngineData>(*config->pricingEngineData());
    edCopy->globalParameters()["GenerateAdditionalResults"] = "false";
    edCopy->globalParameters()["RunType"] = "Exposure";

    map<MarketContext, string> configurations;
    configurations[MarketContext::irCalibration] = lgmCalibConfig;
    configurations[MarketContext::fxCalibration] = fxCalibConfig;
    configurations[MarketContext::pricing] = simConfig;

    auto engineFactory = QuantLib::ext::make_shared<EngineFactory>(
        edCopy, simMarket, configurations,
        config->refDataManager(), config->iborFallbackConfig());

    portfolio->reset();
    portfolio->build(engineFactory, "xva-aadc");
    BOOST_TEST_MESSAGE("Portfolio built linked to SimMarket, " << portfolio->size() << " trades");

    // ========== 7. ValuationEngine::buildCube() — 1 sample ==========
    auto cubeInterpreter = QuantLib::ext::make_shared<CubeInterpretation>(
        false,  // storeFlows
        sgd->withCloseOutLag(),
        false,  // withExerciseValue
        grid);
    Size cubeDepth = cubeInterpreter->requiredNpvCubeDepth();

    auto cube = QuantLib::ext::make_shared<DoublePrecisionInMemoryCubeN>(
        config->asOfDate(), portfolio->ids(),
        grid->valuationDates(), 1 /*samples*/, cubeDepth);

    auto scenarioData = QuantLib::ext::make_shared<InMemoryAggregationScenarioData>(
        grid->valuationDates().size(), 1 /*samples*/);
    simMarket->aggregationScenarioData() = scenarioData;

    ValuationEngine engine(config->asOfDate(), grid, simMarket);

    vector<QuantLib::ext::shared_ptr<ValuationCalculator>> calculators;
    calculators.push_back(QuantLib::ext::make_shared<NPVCalculator>(config->baseCurrency()));

    engine.buildCube(portfolio, cube, calculators);
    BOOST_TEST_MESSAGE("Cube built: " << portfolio->size() << " trades x "
                       << grid->valuationDates().size() << " dates x 1 sample");

    // Print T0 NPVs from cube
    for (const auto& [id, idx] : cube->idsAndIndexes()) {
        Real t0npv = cube->getT0(idx, 0);
        BOOST_TEST_MESSAGE("  T0 NPV[" << id << "] = " << t0npv);
    }

    // ========== 8. PostProcess → CVA/DVA (on tape) ==========
    map<string, bool> analytics;
    analytics["exerciseNextBreak"] = false;
    analytics["cva"] = true;
    analytics["dva"] = true;
    analytics["fva"] = false;
    analytics["colva"] = false;
    analytics["collateralFloor"] = false;
    analytics["mva"] = false;
    analytics["kva"] = false;
    analytics["dim"] = false;
    analytics["dynamicCredit"] = false;
    analytics["cvaSensi"] = false;
    analytics["flipViewXVA"] = false;
    analytics["creditMigration"] = false;
    analytics["exposureProfilesUseCloseOutValues"] = false;

    PostProcess postProcess(
        portfolio, nettingSetMgr,
        nullptr,  // collateralBalances
        market, simConfig, cube, scenarioData,
        analytics, config->baseCurrency(),
        "None",   // allocationMethod
        0.7,      // marginalAllocationLimit
        0.95,     // quantile
        "Symmetric",  // calculationType
        "BANK",   // dvaName
        "",       // fvaBorrowingCurve
        "",       // fvaLendingCurve
        nullptr,  // dimCalculator
        cubeInterpreter);

    BOOST_TEST_MESSAGE("PostProcess completed");

    // ========== 9. Mark CVA/DVA as AADC outputs ==========
    for (const auto& [nsId, idx] : postProcess.nettingSetIds()) {
        Real cva = postProcess.nettingSetCVA(nsId);
        Real dva = postProcess.nettingSetDVA(nsId);
        BOOST_TEST_MESSAGE("  Recording: CVA[" << nsId << "] = " << cva
                           << ", DVA[" << nsId << "] = " << dva);
        registry.netting_set_cva[nsId] = cva.markAsOutput();
        registry.netting_set_dva[nsId] = dva.markAsOutput();
    }

    // ========== 9b. Probe: read default curve survival prob as output ==========
    aadc::AADCResult cdsProbeRes;
    {
        string cid = "CPTY_A";
        auto cvaDts = market->defaultCurve(cid, simConfig)->curve();
        if (!cvaDts.empty()) {
            Real sp = cvaDts->survivalProbability(
                config->asOfDate() + 5 * QuantLib::Years);
            BOOST_TEST_MESSAGE("  CDS probe: SP(5Y,CPTY_A) = " << sp);
            cdsProbeRes = sp.markAsOutput();
        }
    }

    // ========== 10. Stop recording ==========
    aadc_func->stopRecording();

    auto recordingEnd = chrono::steady_clock::now();
    double recordingSec = chrono::duration<double>(recordingEnd - recordingStart).count();
    BOOST_TEST_MESSAGE("Recording completed in " << fixed << setprecision(1)
                       << recordingSec << "s");

    // Check for passive extractions
    {
        stringstream ss;
        aadc_func->printPassiveExtractLocations(ss, "XVA-Classic");
        string passiveInfo = ss.str();
        if (!passiveInfo.empty()) {
            BOOST_TEST_MESSAGE("Passive extract locations: " << passiveInfo);
        }
    }

    Size numDim = aadc_func->getNumberOfRequiredRandomVariables();
    BOOST_TEST_MESSAGE("Random variates captured: " << numDim);
    BOOST_TEST_MESSAGE("Market inputs: " << registry.inputs.size());

    // ========== 11. Replay: N paths → CVA + dCVA/dMarket ==========
    auto ws = aadc_func->createWorkSpace();
    auto kernel_runner = make_shared<aadc::KernelRunner>(aadc_func, ws);
    // Re-solve during forward so bumped inputs propagate through bootstrap solvers (CDS etc.)
    // kernel_runner->top_context.solver_risk_only = false; // TODO: API removed in current AADC
    auto rng = SobolRsg(numDim, seed, SobolRsg::DirectionIntegers(sobolDir));
    sgd->samples() = numOriginalSamples;  // restore
    Size avxSize = mmSize<mmType>();
    Size avxSamples = numOriginalSamples / avxSize;
    BOOST_REQUIRE(numOriginalSamples % avxSize == 0);

    BOOST_TEST_MESSAGE("Replay: " << numOriginalSamples << " paths ("
                       << avxSamples << " AVX iterations)");

    // Pre-generate random numbers (Sobol + inverse normal)
    auto replayStart = chrono::steady_clock::now();

    vector<mmType> rnValues(numDim * avxSamples);
    for (Size avx_i = 0; avx_i < avxSamples; ++avx_i) {
        for (Size avx = 0; avx < avxSize; ++avx) {
            auto seq = rng.nextSequence();
            for (Size j = 0; j < numDim; ++j) {
                toDblPtr(rnValues[avx_i * numDim + j])[avx] =
                    AAD_PASSIVE(InverseCumulativeNormal::standard_value(seq.value[j]));
            }
        }
    }

    // Forward pass: accumulate CVA across paths
    // Must set all inputs to recording values before each forward (workspace inputs are uninitialized)
    double cvaSum = 0.0, dvaSum = 0.0;
    for (Size avx_i = 0; avx_i < avxSamples; ++avx_i) {
        ws->setArray(&rnValues[avx_i * numDim]);
        for (Size ii = 0; ii < registry.inputs.size(); ++ii)
            ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
        kernel_runner->forward();

        for (auto& [nsId, cvaRes] : registry.netting_set_cva) {
            auto v = ws->val(cvaRes);
            for (Size avx = 0; avx < avxSize; ++avx)
                cvaSum += toDblPtr(v)[avx];
        }
        for (auto& [nsId, dvaRes] : registry.netting_set_dva) {
            auto v = ws->val(dvaRes);
            for (Size avx = 0; avx < avxSize; ++avx)
                dvaSum += toDblPtr(v)[avx];
        }
    }
    double cvaAvg = cvaSum / numOriginalSamples;
    double dvaAvg = dvaSum / numOriginalSamples;

    auto forwardEnd = chrono::steady_clock::now();
    double forwardSec = chrono::duration<double>(forwardEnd - replayStart).count();

    BOOST_TEST_MESSAGE("Forward replay completed in " << fixed << setprecision(2)
                       << forwardSec << "s");
    BOOST_TEST_MESSAGE("CVA (avg " << numOriginalSamples << " paths) = " << cvaAvg);
    BOOST_TEST_MESSAGE("DVA (avg " << numOriginalSamples << " paths) = " << dvaAvg);

    // Reverse pass: accumulate dCVA/dMarket
    vector<double> cvaSensi(registry.inputs.size(), 0.0);
    double pathWeight = 1.0 / numOriginalSamples;

    for (Size avx_i = 0; avx_i < avxSamples; ++avx_i) {
        ws->setArray(&rnValues[avx_i * numDim]);
        for (Size ii = 0; ii < registry.inputs.size(); ++ii)
            ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
        kernel_runner->forward();
        ws->resetDiff();

        // Seed CVA adjoint (all AVX lanes)
        for (auto& [nsId, cvaRes] : registry.netting_set_cva) {
            ws->diff(cvaRes) = _mm256_set1_pd(pathWeight);
        }
        kernel_runner->reverse();

        // Accumulate market adjoints
        for (Size i = 0; i < registry.inputs.size(); ++i) {
            auto d = ws->diff(registry.inputs[i].second);
            for (Size avx = 0; avx < avxSize; ++avx)
                cvaSensi[i] += toDblPtr(d)[avx];
        }
    }

    auto reverseEnd = chrono::steady_clock::now();
    double reverseSec = chrono::duration<double>(reverseEnd - forwardEnd).count();

    BOOST_TEST_MESSAGE("Reverse replay completed in " << fixed << setprecision(2)
                       << reverseSec << "s");

    // ========== 12. Output sensitivities ==========
    BOOST_TEST_MESSAGE("\n=== CVA Market Sensitivities (non-zero) ===");
    Size nonZeroCount = 0;
    Size irCount = 0, fxCount = 0, cdsCount = 0;
    for (Size i = 0; i < registry.inputs.size(); ++i) {
        if (std::abs(cvaSensi[i]) > 1e-10) {
            BOOST_TEST_MESSAGE("  dCVA/d(" << registry.inputs[i].first
                               << ") = " << scientific << setprecision(6) << cvaSensi[i]);
            nonZeroCount++;
        }
        // Count by type
        const auto& name = registry.inputs[i].first;
        if (name.find("IR_SWAP") != string::npos || name.find("ZERO") != string::npos ||
            name.find("OIS") != string::npos || name.find("SOFR") != string::npos ||
            name.find("FedFunds") != string::npos || name.find("EURIBOR") != string::npos ||
            name.find("ESTER") != string::npos) {
            irCount++;
            if (std::abs(cvaSensi[i]) > 1e-20)
                BOOST_TEST_MESSAGE("  [IR] " << name << " = " << scientific << cvaSensi[i]);
        }
        if (name.find("FX/") != string::npos || name.find("EURUSD") != string::npos) {
            fxCount++;
            if (std::abs(cvaSensi[i]) > 1e-20)
                BOOST_TEST_MESSAGE("  [FX] " << name << " = " << scientific << cvaSensi[i]);
        }
        if (name.find("CDS") != string::npos || name.find("RECOVERY") != string::npos)
            cdsCount++;
    }
    BOOST_TEST_MESSAGE("Non-zero sensitivities: " << nonZeroCount << " / " << registry.inputs.size());
    BOOST_TEST_MESSAGE("Input counts: IR=" << irCount << " FX=" << fxCount << " CDS=" << cdsCount);

    // Helper: run forward pass with all inputs set to recording values, optionally bump one
    auto runForwardCVA = [&](Size bumpIdx = SIZE_MAX, double bumpSize = 0.0) -> double {
        double sum = 0.0;
        for (Size avx_i = 0; avx_i < avxSamples; ++avx_i) {
            ws->setArray(&rnValues[avx_i * numDim]);
            for (Size ii = 0; ii < registry.inputs.size(); ++ii)
                ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
            if (bumpIdx < registry.inputs.size())
                ws->val(registry.inputs[bumpIdx].second) =
                    _mm256_set1_pd(registry.input_values[bumpIdx] + bumpSize);
            kernel_runner->forward();
            for (auto& [nsId, cvaRes] : registry.netting_set_cva) {
                auto v = ws->val(cvaRes);
                for (Size avx = 0; avx < avxSize; ++avx)
                    sum += toDblPtr(v)[avx];
            }
        }
        return sum / numOriginalSamples;
    };

    // Recompute base CVA with all inputs explicitly set (reference for FD)
    double cvaBaseFD = runForwardCVA();
    BOOST_TEST_MESSAGE("FD base CVA (all inputs set) = " << cvaBaseFD);
    BOOST_TEST_MESSAGE("Main loop CVA = " << cvaAvg << " (diff = " << (cvaBaseFD - cvaAvg) << ")");

    // FD checks by market input type
    // Helper: find input with largest |AAD| matching a name pattern
    auto findLargestSensi = [&](const string& pattern, const string& exclude = "") -> Size {
        Size bestIdx = SIZE_MAX;
        double bestAbs = 0.0;
        for (Size i = 0; i < registry.inputs.size(); ++i) {
            const auto& name = registry.inputs[i].first;
            if (name.find(pattern) == string::npos) continue;
            if (!exclude.empty() && name.find(exclude) != string::npos) continue;
            if (std::abs(cvaSensi[i]) > bestAbs && std::isfinite(cvaSensi[i])) {
                bestAbs = std::abs(cvaSensi[i]);
                bestIdx = i;
            }
        }
        return bestIdx;
    };

    auto runFDCheck = [&](Size idx, const string& label, double tolerance = 0.01,
                          double bumpOverride = 0.0) {
        if (idx == SIZE_MAX) {
            BOOST_TEST_MESSAGE("FD[" << label << "]: no non-zero sensitivity found");
            return;
        }
        double h = bumpOverride;
        if (h == 0.0) {
            h = std::abs(registry.input_values[idx]) * 1e-4;
            if (h < 1e-6) h = 1e-6;
        }

        double cvaBumped = runForwardCVA(idx, h);
        double fdDelta = (cvaBumped - cvaBaseFD) / h;
        double relErr = (std::abs(fdDelta) > 1e-12)
            ? std::abs(cvaSensi[idx] - fdDelta) / std::abs(fdDelta) : 0.0;

        BOOST_TEST_MESSAGE("FD[" << label << " " << registry.inputs[idx].first << "]: AAD="
            << scientific << setprecision(6) << cvaSensi[idx]
            << " FD=" << fdDelta << " relErr=" << fixed << setprecision(4) << relErr * 100 << "%"
            << " (h=" << scientific << h << ")");
        BOOST_CHECK_MESSAGE(relErr < tolerance,
            "FD validation failed for " << registry.inputs[idx].first
            << ": relErr=" << relErr * 100 << "%");
    };

    // IR: USD zero rate
    runFDCheck(findLargestSensi("ZERO/RATE/USD"), "IR-USD");
    // IR: EUR zero rate
    runFDCheck(findLargestSensi("ZERO/RATE/EUR"), "IR-EUR");
    // FX
    runFDCheck(findLargestSensi("FX/RATE"), "FX");
    // CDS spread — diagnostics and FD check
    {
        Size cdsIdx = findLargestSensi("CDS/CREDIT_SPREAD");
        if (cdsIdx != SIZE_MAX) {
            // Print ALL CDS inputs for debugging
            BOOST_TEST_MESSAGE("  CDS inputs:");
            for (Size i = 0; i < registry.inputs.size(); ++i) {
                if (registry.inputs[i].first.find("CDS/") != string::npos ||
                    registry.inputs[i].first.find("RECOVERY") != string::npos) {
                    BOOST_TEST_MESSAGE("    [" << i << "] " << registry.inputs[i].first
                        << " val=" << registry.input_values[i]
                        << " arg_idx=" << registry.inputs[i].second.getIndex()
                        << " AAD=" << scientific << cvaSensi[i]);
                }
            }
            // Verify workspace bump is actually applied
            {
                auto cdsArg = registry.inputs[cdsIdx].second;
                double base = registry.input_values[cdsIdx];
                // Set all inputs to base, bump CDS
                for (Size ii = 0; ii < registry.inputs.size(); ++ii)
                    ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
                ws->val(cdsArg) = _mm256_set1_pd(base + 0.001);
                double readBack = toDblPtr(ws->val(cdsArg))[0];
                BOOST_TEST_MESSAGE("  CDS bump verify: set=" << (base + 0.001) << " readback=" << readBack
                    << " match=" << (readBack == base + 0.001 ? "YES" : "NO"));

                // Also check if there are overlapping arg indices
                for (Size j = 0; j < registry.inputs.size(); ++j) {
                    if (j != cdsIdx && registry.inputs[j].second.getIndex() == cdsArg.getIndex()) {
                        BOOST_TEST_MESSAGE("  WARNING: arg index collision at " << cdsArg.getIndex()
                            << " between [" << cdsIdx << "]=" << registry.inputs[cdsIdx].first
                            << " and [" << j << "]=" << registry.inputs[j].first);
                    }
                }
            }
            // Test: set ALL CDS inputs to wildly different values
            {
                double sum = 0.0;
                for (Size avx_i = 0; avx_i < avxSamples; ++avx_i) {
                    ws->setArray(&rnValues[avx_i * numDim]);
                    for (Size ii = 0; ii < registry.inputs.size(); ++ii)
                        ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
                    // Bump ALL CDS spreads to 10x
                    for (Size ii = 0; ii < registry.inputs.size(); ++ii) {
                        if (registry.inputs[ii].first.find("CDS/CREDIT_SPREAD") != string::npos)
                            ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii] * 10.0);
                    }
                    kernel_runner->forward();
                    for (auto& [nsId, cvaRes] : registry.netting_set_cva) {
                        auto v = ws->val(cvaRes);
                        for (Size avx = 0; avx < avxSize; ++avx)
                            sum += toDblPtr(v)[avx];
                    }
                }
                double allBumpedCVA = sum / numOriginalSamples;
                BOOST_TEST_MESSAGE("  CDS ALL 10x bump: base=" << cvaBaseFD << " bumped=" << allBumpedCVA
                    << " diff=" << (allBumpedCVA - cvaBaseFD));

                // Also check probe output
                {
                    double probeBase = 0.0, probeBumped = 0.0;
                    // base
                    ws->setArray(&rnValues[0]);
                    for (Size ii = 0; ii < registry.inputs.size(); ++ii)
                        ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
                    kernel_runner->forward();
                    probeBase = toDblPtr(ws->val(cdsProbeRes))[0];
                    // bumped
                    ws->setArray(&rnValues[0]);
                    for (Size ii = 0; ii < registry.inputs.size(); ++ii)
                        ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
                    for (Size ii = 0; ii < registry.inputs.size(); ++ii) {
                        if (registry.inputs[ii].first.find("CDS/CREDIT_SPREAD") != string::npos)
                            ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii] * 10.0);
                    }
                    kernel_runner->forward();
                    probeBumped = toDblPtr(ws->val(cdsProbeRes))[0];
                    BOOST_TEST_MESSAGE("  CDS probe SP(5Y): base=" << probeBase << " bumped=" << probeBumped
                        << " diff=" << (probeBumped - probeBase));
                }
            }
            double val = registry.input_values[cdsIdx];
            runFDCheck(cdsIdx, "CDS", 0.05, val * 0.01);
        }
    }
    // Recovery rate — test multiple bump sizes
    {
        Size recIdx = findLargestSensi("RECOVERY_RATE");
        if (recIdx != SIZE_MAX) {
            double val = registry.input_values[recIdx];
            for (double hh : {1e-6, 1e-5, 1e-4, 1e-3, val * 0.01}) {
                double bCVA = runForwardCVA(recIdx, hh);
                double fd = (bCVA - cvaBaseFD) / hh;
                BOOST_TEST_MESSAGE("  Recovery bump h=" << scientific << hh
                    << " FD=" << fd << " AAD=" << cvaSensi[recIdx]
                    << " diff=" << (bCVA - cvaBaseFD));
            }
        }
    }
    // Swaption vol USD
    runFDCheck(findLargestSensi("SWAPTION/RATE_SLNVOL/USD"), "SwaptionVol-USD");
    // Swaption vol EUR
    runFDCheck(findLargestSensi("SWAPTION/RATE_SLNVOL/EUR"), "SwaptionVol-EUR");
    // Swaption shift
    runFDCheck(findLargestSensi("SWAPTION/SHIFT"), "SwaptionShift");

    // Basic sanity checks
    BOOST_CHECK(std::abs(cvaAvg) > 0.0);  // CVA should be non-zero for this portfolio
    BOOST_CHECK(nonZeroCount > 0);          // Should have some market sensitivities
}

BOOST_AUTO_TEST_CASE(testXvaCvaFdValidation) {
    auto config = buildConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping FD validation - config not found");
        return;
    }

    auto dir = getSampleInputsDir();
    auto inputDir = dir / "Input";

    // Load config
    string simConfigFile = (inputDir / "simulation_xva_poc.xml").string();

    auto sgd = QuantLib::ext::make_shared<ScenarioGeneratorData>();
    sgd->fromFile(simConfigFile);

    auto camData = QuantLib::ext::make_shared<CrossAssetModelData>();
    camData->fromFile(simConfigFile);

    auto simMarketParams = QuantLib::ext::make_shared<ScenarioSimMarketParameters>();
    simMarketParams->fromFile(simConfigFile);

    auto nettingSetMgr = QuantLib::ext::make_shared<NettingSetManager>();
    nettingSetMgr->fromFile((inputDir / "netting.xml").string());

    Size numOriginalSamples = sgd->samples();
    long seed = sgd->seed();
    auto sobolDir = sgd->directionIntegers();

    string simConfig = Market::defaultConfiguration;
    auto confIt = config->marketConfigurations().find(MarketContext::pricing);
    if (confIt != config->marketConfigurations().end())
        simConfig = confIt->second;

    // ========== Pure ORE bump-and-revalue: no AADC, full pipeline ==========
    // Helper: run full ORE xVA pipeline from scratch and return CVA.
    // Optionally bump a named quote by `h` in the loader before building.
    auto runFullOreCva = [&](const string& bumpQuoteName = "", double h = 0.0) -> double {
        // Bump the quote in the raw loader
        QuantLib::ext::shared_ptr<SimpleQuote> sq;
        double origVal = 0.0;
        if (!bumpQuoteName.empty() && h != 0.0) {
            auto md = config->loader()->get(bumpQuoteName, config->asOfDate());
            sq = QuantLib::ext::dynamic_pointer_cast<SimpleQuote>(md->quote().currentLink());
            origVal = AAD_PASSIVE(sq->value());
            sq->setValue(origVal + h);
        }

        // Build fresh TodaysMarket from raw loader (not AADCLoader)
        auto fallbackConfig = config->iborFallbackConfig()
            ? config->iborFallbackConfig()
            : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig());

        QuantLib::ext::shared_ptr<Market> todaysMarket = QuantLib::ext::make_shared<TodaysMarket>(
            config->asOfDate(), config->todaysMarketParams(), config->loader(),
            config->curveConfigs(), true, true, false,
            config->refDataManager(), true, fallbackConfig);

        // Build CAM
        CrossAssetModelBuilder camBuilder(
            todaysMarket, camData, "inccy", Market::defaultConfiguration,
            Market::defaultConfiguration, Market::defaultConfiguration,
            Market::defaultConfiguration, simConfig, false, true);
        auto model = *camBuilder.model();

        // Build SimMarket + ScenarioGenerator
        auto fixingManager = QuantLib::ext::make_shared<FixingManager>(config->asOfDate());
        auto simMarket = QuantLib::ext::make_shared<ScenarioSimMarket>(
            todaysMarket, simMarketParams, fixingManager, simConfig,
            *config->curveConfigs(), *config->todaysMarketParams(),
            true, false, true, true, fallbackConfig);

        auto grid = sgd->getGrid();
        ScenarioGeneratorBuilder sgb(sgd);
        auto sf = QuantLib::ext::make_shared<SimpleScenarioFactory>(true);
        auto scenarioGenerator = sgb.build(model, sf, simMarketParams,
            config->asOfDate(), todaysMarket, simConfig,
            QuantLib::ext::make_shared<MultiPathGeneratorFactory>());
        simMarket->scenarioGenerator() = scenarioGenerator;

        // Build portfolio
        auto edCopy = QuantLib::ext::make_shared<EngineData>(*config->pricingEngineData());
        edCopy->globalParameters()["GenerateAdditionalResults"] = "false";
        edCopy->globalParameters()["RunType"] = "Exposure";

        map<MarketContext, string> cfgs;
        cfgs[MarketContext::irCalibration] = "inccy";
        cfgs[MarketContext::fxCalibration] = Market::defaultConfiguration;
        cfgs[MarketContext::pricing] = simConfig;

        auto ef = QuantLib::ext::make_shared<EngineFactory>(
            edCopy, simMarket, cfgs,
            config->refDataManager(), fallbackConfig);


        auto pf = QuantLib::ext::make_shared<Portfolio>();
        pf->fromFile((inputDir / "portfolio_xva_poc.xml").string());
        pf->build(ef, "xva-fd");

        // Build cube
        auto cubeInterpreter = QuantLib::ext::make_shared<CubeInterpretation>(
            false, sgd->withCloseOutLag(), false, grid);
        Size cubeDepth = cubeInterpreter->requiredNpvCubeDepth();

        auto cube = QuantLib::ext::make_shared<DoublePrecisionInMemoryCubeN>(
            config->asOfDate(), pf->ids(), grid->valuationDates(),
            numOriginalSamples, cubeDepth);

        auto scenarioData = QuantLib::ext::make_shared<InMemoryAggregationScenarioData>(
            grid->valuationDates().size(), numOriginalSamples);
        simMarket->aggregationScenarioData() = scenarioData;

        ValuationEngine ve(config->asOfDate(), grid, simMarket);
        vector<QuantLib::ext::shared_ptr<ValuationCalculator>> calcs;
        calcs.push_back(QuantLib::ext::make_shared<NPVCalculator>(config->baseCurrency()));
        ve.buildCube(pf, cube, calcs);

        // PostProcess → CVA
        map<string, bool> ana;
        ana["exerciseNextBreak"] = false;
        ana["cva"] = true; ana["dva"] = true;
        ana["fva"] = false; ana["colva"] = false; ana["collateralFloor"] = false;
        ana["mva"] = false; ana["kva"] = false; ana["dim"] = false;
        ana["dynamicCredit"] = false; ana["cvaSensi"] = false;
        ana["flipViewXVA"] = false; ana["creditMigration"] = false;
        ana["exposureProfilesUseCloseOutValues"] = false;

        PostProcess pp(pf, nettingSetMgr, nullptr, todaysMarket, simConfig,
            cube, scenarioData, ana, config->baseCurrency(),
            "None", 0.7, 0.95, "Symmetric", "BANK", "", "",
            nullptr, cubeInterpreter);

        double cva = 0.0;
        for (const auto& [nsId, idx] : pp.nettingSetIds())
            cva += AAD_PASSIVE(pp.nettingSetCVA(nsId));

        // Restore original quote value
        if (sq)
            sq->setValue(origVal);

        return cva;
    };

    // ========== AAD: record once, compute sensitivities ==========
    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskT0Pricing;
    registry.markIRQuotes = true;
    sgd->samples() = 1;

    auto aadc_func = make_shared<AADCFunctions<mmType>>();
    aadc_func->startRecording();

    config->resetMarketForRecording();
    auto market = config->market();

    CrossAssetModelBuilder camBuilder(
        market, camData, "inccy", Market::defaultConfiguration,
        Market::defaultConfiguration, Market::defaultConfiguration,
        Market::defaultConfiguration, simConfig, false, true);
    auto model = *camBuilder.model();

    auto fixingManager = QuantLib::ext::make_shared<FixingManager>(config->asOfDate());
    auto simMarket = QuantLib::ext::make_shared<ScenarioSimMarket>(
        market, simMarketParams, fixingManager, simConfig,
        *config->curveConfigs(), *config->todaysMarketParams(),
        true, false, true, true, config->iborFallbackConfig());

    auto grid = sgd->getGrid();
    ScenarioGeneratorBuilder sgb(sgd);
    auto sf = QuantLib::ext::make_shared<SimpleScenarioFactory>(true);
    auto scenarioGenerator = sgb.build(model, sf, simMarketParams,
        config->asOfDate(), market, simConfig,
        QuantLib::ext::make_shared<MultiPathGeneratorFactory>());
    simMarket->scenarioGenerator() = scenarioGenerator;

    auto edCopy = QuantLib::ext::make_shared<EngineData>(*config->pricingEngineData());
    edCopy->globalParameters()["GenerateAdditionalResults"] = "false";
    edCopy->globalParameters()["RunType"] = "Exposure";

    map<MarketContext, string> cfgs;
    cfgs[MarketContext::irCalibration] = "inccy";
    cfgs[MarketContext::fxCalibration] = Market::defaultConfiguration;
    cfgs[MarketContext::pricing] = simConfig;

    auto ef = QuantLib::ext::make_shared<EngineFactory>(
        edCopy, simMarket, cfgs,
        config->refDataManager(), config->iborFallbackConfig());

    auto portfolio = QuantLib::ext::make_shared<Portfolio>();
    portfolio->fromFile((inputDir / "portfolio_xva_poc.xml").string());
    portfolio->build(ef, "xva-fd");

    auto cubeInterpreter = QuantLib::ext::make_shared<CubeInterpretation>(
        false, sgd->withCloseOutLag(), false, grid);
    Size cubeDepth = cubeInterpreter->requiredNpvCubeDepth();

    auto cube = QuantLib::ext::make_shared<DoublePrecisionInMemoryCubeN>(
        config->asOfDate(), portfolio->ids(), grid->valuationDates(), 1, cubeDepth);

    auto scenarioData = QuantLib::ext::make_shared<InMemoryAggregationScenarioData>(
        grid->valuationDates().size(), 1);
    simMarket->aggregationScenarioData() = scenarioData;

    ValuationEngine ve(config->asOfDate(), grid, simMarket);
    vector<QuantLib::ext::shared_ptr<ValuationCalculator>> calcs;
    calcs.push_back(QuantLib::ext::make_shared<NPVCalculator>(config->baseCurrency()));
    ve.buildCube(portfolio, cube, calcs);

    {
        map<string, bool> ana;
        ana["exerciseNextBreak"] = false;
        ana["cva"] = true; ana["dva"] = true;
        ana["fva"] = false; ana["colva"] = false; ana["collateralFloor"] = false;
        ana["mva"] = false; ana["kva"] = false; ana["dim"] = false;
        ana["dynamicCredit"] = false; ana["cvaSensi"] = false;
        ana["flipViewXVA"] = false; ana["creditMigration"] = false;
        ana["exposureProfilesUseCloseOutValues"] = false;

        PostProcess pp(portfolio, nettingSetMgr, nullptr, market, simConfig,
            cube, scenarioData, ana, config->baseCurrency(),
            "None", 0.7, 0.95, "Symmetric", "BANK", "", "",
            nullptr, cubeInterpreter);

        for (const auto& [nsId, idx] : pp.nettingSetIds()) {
            Real cva = pp.nettingSetCVA(nsId);
            registry.netting_set_cva[nsId] = cva.markAsOutput();
        }
    }

    aadc_func->stopRecording();
    sgd->samples() = numOriginalSamples;

    // Replay: forward + reverse for AAD sensitivities
    Size numDim = aadc_func->getNumberOfRequiredRandomVariables();
    auto ws = aadc_func->createWorkSpace();
    auto kr = make_shared<aadc::KernelRunner>(aadc_func, ws);
    Size avxSize = mmSize<mmType>();
    Size avxSamples = numOriginalSamples / avxSize;
    BOOST_REQUIRE(numOriginalSamples % avxSize == 0);

    // Pre-generate random numbers
    auto rng = SobolRsg(numDim, seed, SobolRsg::DirectionIntegers(sobolDir));
    vector<mmType> rnValues(numDim * avxSamples);
    for (Size avx_i = 0; avx_i < avxSamples; ++avx_i) {
        for (Size avx = 0; avx < avxSize; ++avx) {
            auto seq = rng.nextSequence();
            for (Size j = 0; j < numDim; ++j)
                toDblPtr(rnValues[avx_i * numDim + j])[avx] =
                    AAD_PASSIVE(InverseCumulativeNormal::standard_value(seq.value[j]));
        }
    }

    // Reverse pass: accumulate dCVA/dMarket
    vector<double> cvaSensi(registry.inputs.size(), 0.0);
    double pathWeight = 1.0 / numOriginalSamples;
    double cvaAadSum = 0.0;

    for (Size avx_i = 0; avx_i < avxSamples; ++avx_i) {
        ws->setArray(&rnValues[avx_i * numDim]);
        for (Size ii = 0; ii < registry.inputs.size(); ++ii)
            ws->val(registry.inputs[ii].second) = _mm256_set1_pd(registry.input_values[ii]);
        kr->forward();
        for (auto& [nsId, cvaRes] : registry.netting_set_cva) {
            auto v = ws->val(cvaRes);
            for (Size avx = 0; avx < avxSize; ++avx)
                cvaAadSum += toDblPtr(v)[avx];
        }
        ws->resetDiff();
        for (auto& [nsId, cvaRes] : registry.netting_set_cva)
            ws->diff(cvaRes) = _mm256_set1_pd(pathWeight);
        kr->reverse();
        for (Size i = 0; i < registry.inputs.size(); ++i) {
            auto d = ws->diff(registry.inputs[i].second);
            for (Size avx = 0; avx < avxSize; ++avx)
                cvaSensi[i] += toDblPtr(d)[avx];
        }
    }
    double cvaAad = cvaAadSum / numOriginalSamples;
    BOOST_TEST_MESSAGE("AAD CVA = " << cvaAad);

    // ========== Pure ORE FD validation: full pipeline bump-and-revalue ==========
    BOOST_TEST_MESSAGE("Running pure ORE base CVA (full pipeline, " << numOriginalSamples << " paths)...");
    double cvaBase = runFullOreCva();
    BOOST_TEST_MESSAGE("ORE base CVA = " << cvaBase);
    BOOST_TEST_MESSAGE("AAD-ORE CVA diff = " << (cvaAad - cvaBase));

    // Find inputs to FD-validate: pick largest |AAD| from each risk type
    auto findLargestSensi = [&](const string& pattern, const string& exclude = "") -> Size {
        Size bestIdx = SIZE_MAX;
        double bestAbs = 0.0;
        for (Size i = 0; i < registry.inputs.size(); ++i) {
            const auto& name = registry.inputs[i].first;
            if (name.find(pattern) == string::npos) continue;
            if (!exclude.empty() && name.find(exclude) != string::npos) continue;
            if (std::abs(cvaSensi[i]) > bestAbs && std::isfinite(cvaSensi[i])) {
                bestAbs = std::abs(cvaSensi[i]);
                bestIdx = i;
            }
        }
        return bestIdx;
    };

    auto runOreFDCheck = [&](Size idx, const string& label, double tolerance = 0.05) {
        if (idx == SIZE_MAX) {
            BOOST_TEST_MESSAGE("FD[" << label << "]: no non-zero sensitivity found");
            return;
        }
        const string& quoteName = registry.inputs[idx].first;
        double val = registry.input_values[idx];
        double h = std::abs(val) * 1e-4;
        if (h < 1e-6) h = 1e-6;

        BOOST_TEST_MESSAGE("FD[" << label << "] bumping " << quoteName
            << " val=" << val << " h=" << scientific << h << " ...");
        double cvaBumped = runFullOreCva(quoteName, h);
        double fdDelta = (cvaBumped - cvaBase) / h;
        double aadDelta = cvaSensi[idx];
        double relErr = (std::abs(fdDelta) > 1e-12)
            ? std::abs(aadDelta - fdDelta) / std::abs(fdDelta) : 0.0;

        BOOST_TEST_MESSAGE("FD[" << label << " " << quoteName << "]: AAD="
            << scientific << setprecision(6) << aadDelta
            << " FD=" << fdDelta << " relErr=" << fixed << setprecision(4) << relErr * 100 << "%");
        BOOST_CHECK_MESSAGE(relErr < tolerance,
            "FD validation failed for " << quoteName << ": relErr=" << relErr * 100 << "%");
    };

    // FD checks for each risk type
    runOreFDCheck(findLargestSensi("ZERO/RATE/USD"), "IR-USD");
    runOreFDCheck(findLargestSensi("ZERO/RATE/EUR"), "IR-EUR");
    runOreFDCheck(findLargestSensi("FX/RATE"), "FX");
    runOreFDCheck(findLargestSensi("CDS/CREDIT_SPREAD/CPTY_A"), "CDS-CPTY_A");
    runOreFDCheck(findLargestSensi("RECOVERY_RATE"), "Recovery");
    runOreFDCheck(findLargestSensi("SWAPTION/RATE_SLNVOL/USD"), "SwaptionVol-USD");
    runOreFDCheck(findLargestSensi("SWAPTION/RATE_SLNVOL/EUR"), "SwaptionVol-EUR");
    runOreFDCheck(findLargestSensi("SWAPTION/SHIFT"), "SwaptionShift");
}

BOOST_AUTO_TEST_SUITE_END()
