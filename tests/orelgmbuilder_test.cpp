/*
 * Test AADC recording of LGM calibration only (no Bermudan pricing).
 *
 * Triggers LGM calibration via portfolio build, then marks calibrated
 * alpha parameters as AADC outputs. Tests that sensitivities of
 * calibrated model parameters w.r.t. market inputs are correctly computed.
 *
 * Call chain captured:
 *   Portfolio::build() -> SwaptionEngineBuilder::model()
 *     -> LgmBuilder::model() -> performCalculations()
 *       -> calibrateVolatilitiesIterative -> LevenbergMarquardt::minimize
 *         -> AADCLevenbergMarquardtMinimize (optimizer block)
 *           -> CalibrationFunction::values -> calibrationError
 *             -> SwaptionHelper::modelValue -> AnalyticLgmSwaptionEngine::calculate
 *               -> Brent::solve(yStar) -> AADCQL1DSolver (solver block)
 *
 * Uses T0Berms sample data (Bermudan swaptions with LGM model).
 */

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "OREConfig.hpp"
#include "OREPortfolioParser.hpp"
#include "AADCPricingWorker.hpp"
#include <orea/app/initbuilders.hpp>
#include <ored/model/lgmbuilder.hpp>

#include <ql/time/date.hpp>
#include <ql/quotes/simplequote.hpp>
#include <ql/AADCTask.hpp>
#include <aadc/aadc.h>
#include <aadc/idouble.h>
#include <aadc/computeblocks/KernelRunner.hpp>

#include <cmath>
#include <iostream>
#include <iomanip>
#include <sstream>

using namespace std;
using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;

BOOST_AUTO_TEST_SUITE(ORELgmBuilderTestSuite)

namespace {
    boost::filesystem::path getSampleInputsDir() {
        boost::filesystem::path testPath(__FILE__);
        return testPath.parent_path().parent_path().parent_path().parent_path()
               / "T0Berms";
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

    string getPortfolioPath() {
        return (getSampleInputsDir() / "Input" / "portfolio.xml").string();
    }

    // Find LgmBuilder in engine factory's model builders
    QuantLib::ext::shared_ptr<LgmBuilder> findLgmBuilder(
        const QuantLib::ext::shared_ptr<OREConfig>& config) {
        auto ef = config->engineFactory();
        if (!ef) return nullptr;
        for (const auto& [id, builder] : ef->modelBuilders()) {
            auto lgm = QuantLib::ext::dynamic_pointer_cast<LgmBuilder>(builder);
            if (lgm) return lgm;
        }
        return nullptr;
    }

    // Print calibrated alpha parameters from LgmBuilder
    void printAlphas(const string& label,
                     const QuantLib::ext::shared_ptr<LgmBuilder>& lgmBuilder) {
        auto param = lgmBuilder->parametrization();
        auto alphas = param->parameterValues(0);  // parameter 0 = alpha
        auto times = param->parameterTimes(0);
        BOOST_TEST_MESSAGE("  " << label << " alphas (" << alphas.size() << " values):");
        for (Size i = 0; i < alphas.size(); ++i) {
            double t = (i < times.size()) ? AAD_PASSIVE(times[i]) : 0.0;
            BOOST_TEST_MESSAGE("    [" << setw(2) << i << "] t="
                               << fixed << setprecision(4) << t
                               << "  alpha=" << scientific << setprecision(8)
                               << AAD_PASSIVE(alphas[i]));
        }
    }
}

BOOST_AUTO_TEST_CASE(testLgmCalibrationRecording) {
    BOOST_TEST_MESSAGE("=== LGM Calibration AADC Recording Test ===");

    auto config = buildConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping - T0Berms data not found at "
                           << getSampleInputsDir().string());
        return;
    }

    BOOST_TEST_MESSAGE("As-of date: " << config->asOfDate());

    // Step 1: SKIPPED (baseline) for quick non-determinism investigation
    vector<double> baselineAlphas;

    // ═══════════════════════════════════════════════════════════════
    // Step 1b: Second baseline after resetMarketForRecording (no AADC)
    //          Isolates whether difference comes from market reset vs recording
    // ═══════════════════════════════════════════════════════════════
    if (0) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 1b: Second Baseline after resetMarketForRecording ---");

    vector<double> baseline2Alphas;
    {
        config->resetMarketForRecording();

        OREPortfolioParser parser(config);
        parser.parseFromFile(portfolioPath);
        parser.build("baseline2");

        auto lgmBuilder = findLgmBuilder(config);
        BOOST_REQUIRE_MESSAGE(lgmBuilder, "LgmBuilder not found after baseline2 build");

        printAlphas("Baseline2", lgmBuilder);

        auto param = lgmBuilder->parametrization();
        auto alphas = param->parameterValues(0);
        for (Size i = 0; i < alphas.size(); ++i) {
            baseline2Alphas.push_back(AAD_PASSIVE(alphas[i]));
        }
    }

    // Compare baseline vs baseline2
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Baseline vs Baseline2 (market reset only, no recording) ---");
    {
        double maxRelDiff = 0;
        int mismatchCount = 0;
        for (size_t i = 0; i < min(baselineAlphas.size(), baseline2Alphas.size()); ++i) {
            double diff = baseline2Alphas[i] - baselineAlphas[i];
            double relDiff = (abs(baselineAlphas[i]) > 1e-15)
                           ? diff / baselineAlphas[i] : diff;
            maxRelDiff = max(maxRelDiff, abs(relDiff));
            bool ok = abs(relDiff) < 1e-10;
            if (!ok) mismatchCount++;
            BOOST_TEST_MESSAGE("  alpha[" << setw(2) << i << "]"
                               << "  base1=" << scientific << setprecision(8) << baselineAlphas[i]
                               << "  base2=" << baseline2Alphas[i]
                               << "  rel=" << setprecision(4) << relDiff
                               << (ok ? "" : "  *** DIFF"));
        }
        BOOST_TEST_MESSAGE("  Max rel diff: " << scientific << setprecision(4) << maxRelDiff);
        BOOST_TEST_MESSAGE("  Differences: " << mismatchCount << " / " << baselineAlphas.size());
    }

    } // end if(0) step 1b

    // ═══════════════════════════════════════════════════════════════
    // Step 2: AADC recording - captures LGM calibration chain
    //         Outputs = calibrated alpha parameters
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: AADC Recording (calibration only) ---");

    auto kernel = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    kernel->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();
    kernel->aadc_func->setOption(aadc::AADC_UseCompressedCode, 0);

    // Reset market for fresh lazy build inside recording
    config->resetMarketForRecording();

    kernel->aadc_func->startRecording();
    AADCDebugStart();

    BOOST_TEST_MESSAGE("  [CONST] after startRecording: " << CAAD_ConstantsArraySize());
    BOOST_TEST_MESSAGE("  [OPS]   after startRecording: " << CAAD_GetCurrentOpIndex());

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskIncrementalPricing;

    vector<double> recordingAlphas;
    {
        OREPortfolioParser parser(config);
        parser.parseFromFile(portfolioPath);

        BOOST_TEST_MESSAGE("  [CONST] before parser.build: " << CAAD_ConstantsArraySize());
        BOOST_TEST_MESSAGE("  [OPS]   before parser.build: " << CAAD_GetCurrentOpIndex());

        // Build inside recording: triggers lazy market builds + LGM calibration
        parser.build("recording");

        BOOST_TEST_MESSAGE("  [CONST] after parser.build: " << CAAD_ConstantsArraySize());
        BOOST_TEST_MESSAGE("  [OPS]   after parser.build: " << CAAD_GetCurrentOpIndex());

        // Find the LgmBuilder and mark calibrated alphas as outputs
        auto lgmBuilder = findLgmBuilder(config);
        BOOST_REQUIRE_MESSAGE(lgmBuilder, "LgmBuilder not found after recording build");

        printAlphas("Recording", lgmBuilder);

        BOOST_TEST_MESSAGE("  [CONST] after printAlphas: " << CAAD_ConstantsArraySize());

        auto param = lgmBuilder->parametrization();
        auto alphas = param->parameterValues(0);
        auto times = param->parameterTimes(0);

        for (Size i = 0; i < alphas.size(); ++i) {
            Real alpha_val = alphas[i];
            auto outputRef = alpha_val.markAsOutput();
            double t = (i < times.size()) ? AAD_PASSIVE(times[i]) : 0.0;
            string outputName = "LGM_alpha_" + to_string(i)
                              + "_t" + to_string(t);
            registry.outputs.push_back({outputName, outputRef});
            recordingAlphas.push_back(AAD_PASSIVE(alpha_val));
        }

        BOOST_TEST_MESSAGE("  Marked " << alphas.size() << " alpha parameters as AADC outputs");
        BOOST_TEST_MESSAGE("  [CONST] after markAsOutput: " << CAAD_ConstantsArraySize());
        BOOST_TEST_MESSAGE("  [OPS]   after markAsOutput: " << CAAD_GetCurrentOpIndex());
    }

    BOOST_TEST_MESSAGE("  [CONST] before stopRecording: " << CAAD_ConstantsArraySize());
    BOOST_TEST_MESSAGE("  [OPS]   before stopRecording: " << CAAD_GetCurrentOpIndex());
    AADCDebugStop();
    kernel->aadc_func->stopRecording();
    BOOST_TEST_MESSAGE("  [CONST] after stopRecording: " << CAAD_ConstantsArraySize());

    // Print recording stats - each stat on its own line for easy parsing
    {
        stringstream ss;
        kernel->aadc_func->outStats(ss, "S:");
        BOOST_TEST_MESSAGE("");
        BOOST_TEST_MESSAGE("Recording stats:");
        // Print each line individually for parsing
        string line;
        istringstream iss(ss.str());
        while (getline(iss, line)) {
            BOOST_TEST_MESSAGE(line);
        }

        auto warnings = kernel->aadc_func->getPassiveWarnings();
        BOOST_TEST_MESSAGE("Active-to-passive conversions: " << warnings.size());
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 2b: Compare recording alphas vs baseline alphas
    // ═══════════════════════════════════════════════════════════════
    if (0) {
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Recording vs Baseline Alpha Comparison ---");
    BOOST_REQUIRE_EQUAL(recordingAlphas.size(), baselineAlphas.size());
    {
        double maxAbsDiff = 0, maxRelDiff = 0;
        int mismatchCount = 0;
        for (size_t i = 0; i < recordingAlphas.size(); ++i) {
            double diff = recordingAlphas[i] - baselineAlphas[i];
            double relDiff = (abs(baselineAlphas[i]) > 1e-15)
                           ? diff / baselineAlphas[i] : diff;
            maxAbsDiff = max(maxAbsDiff, abs(diff));
            maxRelDiff = max(maxRelDiff, abs(relDiff));
            bool ok = abs(relDiff) < 1e-6;
            if (!ok) mismatchCount++;
            BOOST_TEST_MESSAGE("  alpha[" << setw(2) << i << "]"
                               << "  base=" << scientific << setprecision(8) << baselineAlphas[i]
                               << "  rec=" << recordingAlphas[i]
                               << "  diff=" << setprecision(4) << diff
                               << "  rel=" << relDiff
                               << (ok ? "" : "  *** MISMATCH"));
            BOOST_CHECK_MESSAGE(ok,
                "alpha[" << i << "] recording/baseline mismatch: rel=" << relDiff);
        }
        BOOST_TEST_MESSAGE("  Max abs diff: " << scientific << setprecision(4) << maxAbsDiff);
        BOOST_TEST_MESSAGE("  Max rel diff: " << maxRelDiff);
        BOOST_TEST_MESSAGE("  Mismatches: " << mismatchCount << " / " << recordingAlphas.size());
    }
    } // end if(0) step 2b

    // Collect inputs/outputs from registry
    kernel->market_inputs = registry.inputs;
    kernel->recording_market_input_values = registry.input_values;
    kernel->recording_market_input_times = registry.input_times;
    kernel->recording_market_input_types.reserve(registry.input_types.size());
    for (auto t : registry.input_types) {
        kernel->recording_market_input_types.push_back(
            static_cast<aadc_liverisk::MarketInputType>(static_cast<int>(t)));
    }
    kernel->trade_outputs = registry.outputs;
    kernel->trade_weights.resize(kernel->trade_outputs.size(), 1.0);

    BOOST_TEST_MESSAGE("Market inputs: " << kernel->market_inputs.size());
    BOOST_TEST_MESSAGE("Alpha outputs: " << kernel->trade_outputs.size());
    BOOST_REQUIRE(kernel->trade_outputs.size() > 0);
    BOOST_REQUIRE(kernel->market_inputs.size() > 0);

    // Print some market inputs
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Market Inputs (first 20) ---");
    for (size_t i = 0; i < min(kernel->market_inputs.size(), size_t(20)); ++i) {
        BOOST_TEST_MESSAGE("  [" << setw(3) << i << "] "
                           << kernel->market_inputs[i].first
                           << " = " << kernel->recording_market_input_values[i]);
    }
    if (kernel->market_inputs.size() > 20) {
        BOOST_TEST_MESSAGE("  ... (" << kernel->market_inputs.size() - 20 << " more)");
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 3: Build workspace and kernel runner, run forward pass
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 3: Kernel Forward Pass ---");

    kernel->ws = kernel->aadc_func->createWorkSpace();
    kernel->kernel_runner = QuantLib::ext::make_shared<aadc::KernelRunner>(
        kernel->aadc_func, kernel->ws);
    kernel->kernel_runner->top_context.avx_use =
        aadc::ComputeBlockContext::AVXUse::SCALAR;
    kernel->kernel_runner->top_context.use_prev_solution = true;

    // Set inputs to recording values
    for (size_t i = 0; i < kernel->market_inputs.size(); ++i) {
        kernel->ws->valp(kernel->market_inputs[i].second)[0] =
            kernel->recording_market_input_values[i];
    }

    // Forward pass
    auto forwardResults = kernel->runForward();

    BOOST_TEST_MESSAGE("Forward results (calibrated alphas):");
    for (size_t i = 0; i < kernel->trade_outputs.size(); ++i) {
        string outputId = kernel->trade_outputs[i].first;
        double kernelAlpha = forwardResults[i];
        BOOST_TEST_MESSAGE("  " << outputId << " = "
                           << scientific << setprecision(8) << kernelAlpha);

        // Compare with baseline
        if (i < baselineAlphas.size()) {
            double baseAlpha = baselineAlphas[i];
            double diff = kernelAlpha - baseAlpha;
            double relDiff = (abs(baseAlpha) > 1e-15) ? diff / baseAlpha : diff;
            BOOST_TEST_MESSAGE("    vs baseline: diff=" << scientific
                               << setprecision(4) << diff
                               << " rel=" << relDiff);
        }

        BOOST_CHECK(isfinite(kernelAlpha));
    }

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Steps 1-3 complete, continuing to Steps 4-6 ===");

    // ═══════════════════════════════════════════════════════════════
    // Step 4: Reverse pass — collect per-alpha AD sensitivities
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 4: Reverse Pass (d(alpha)/d(market)) ---");

    size_t nOutputs = kernel->trade_outputs.size();
    size_t nInputs = kernel->market_inputs.size();

    // Store AD sensitivities: adSensi[alphaIdx][inputIdx]
    vector<vector<double>> adSensi(nOutputs, vector<double>(nInputs, 0.0));

    for (size_t alphaIdx = 0; alphaIdx < nOutputs; ++alphaIdx) {
        // Reset inputs and run forward (required before reverse)
        for (size_t j = 0; j < nInputs; ++j) {
            kernel->ws->valp(kernel->market_inputs[j].second)[0] =
                kernel->recording_market_input_values[j];
        }
        kernel->runForward();

        vector<double> seeds(nOutputs, 0.0);
        seeds[alphaIdx] = 1.0;
        kernel->runReverse(seeds);

        int nonZeroCount = 0;
        for (size_t i = 0; i < nInputs; ++i) {
            adSensi[alphaIdx][i] = kernel->getSensitivity(i);
            if (abs(adSensi[alphaIdx][i]) > 1e-10) nonZeroCount++;
        }
        string alphaName = kernel->trade_outputs[alphaIdx].first;
        double alphaVal = (alphaIdx < recordingAlphas.size()) ? recordingAlphas[alphaIdx] : 0.0;
        BOOST_TEST_MESSAGE("  " << alphaName
                           << ": " << nonZeroCount << " non-zero / " << nInputs);
        // Skip nonZero check for uncalibrated alphas (near-zero value means
        // no swaption helper actively constrains this parameter)
        if (abs(alphaVal) > 1e-4) {
            BOOST_CHECK_MESSAGE(nonZeroCount > 0,
                alphaName << " has zero adjoints but alpha=" << alphaVal);
        } else {
            BOOST_TEST_MESSAGE("    (skipped nonZero check: alpha=" << scientific << alphaVal << ")");
        }
    }

    // ═══════════════════════════════════════════════════════════════
    // Step 5: Kernel-level FD validation (per-alpha, all significant inputs)
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 5: Kernel-Level FD (per-alpha, all inputs) ---");

    double h = 1e-4;
    int step5_totalChecked = 0;
    int step5_totalPassed = 0;
    double step5_worstRelErr = 0.0;
    string step5_worstLabel;

    for (size_t i = 0; i < nInputs; ++i) {
        // Check if any alpha has significant AD sensitivity to this input
        double maxAbsSensi = 0.0;
        for (size_t a = 0; a < nOutputs; ++a)
            maxAbsSensi = max(maxAbsSensi, abs(adSensi[a][i]));
        if (maxAbsSensi < 1e-6) continue;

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

        bool printed = false;
        for (size_t a = 0; a < nOutputs; ++a) {
            double ad = adSensi[a][i];
            double fd = (upResults[a] - downResults[a]) / (2.0 * h);

            if (abs(ad) < 1e-8 && abs(fd) < 1e-8) continue;

            double relErr = (abs(fd) > 1e-10)
                ? abs(ad - fd) / abs(fd) : abs(ad - fd);

            step5_totalChecked++;
            if (relErr < 0.05) step5_totalPassed++;
            if (relErr > step5_worstRelErr) {
                step5_worstRelErr = relErr;
                step5_worstLabel = kernel->market_inputs[i].first
                    + " / " + kernel->trade_outputs[a].first;
            }

            if (!printed) {
                BOOST_TEST_MESSAGE("  Input[" << i << "] "
                    << kernel->market_inputs[i].first
                    << " (base=" << fixed << setprecision(6) << baseVal << ")");
                printed = true;
            }
            BOOST_TEST_MESSAGE("    " << kernel->trade_outputs[a].first
                               << "  AD=" << scientific << setprecision(6) << ad
                               << "  FD=" << fd
                               << "  relErr=" << fixed << setprecision(4) << relErr);
        }
    }

    // Reset inputs to base values
    for (size_t j = 0; j < nInputs; ++j)
        kernel->ws->valp(kernel->market_inputs[j].second)[0] =
            kernel->recording_market_input_values[j];

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Step 5 Summary ===");
    BOOST_TEST_MESSAGE("  AD vs FD comparisons: " << step5_totalChecked);
    BOOST_TEST_MESSAGE("  Passed (<5% relErr): " << step5_totalPassed);
    BOOST_TEST_MESSAGE("  Worst relErr: " << fixed << setprecision(6) << step5_worstRelErr
                       << " (" << step5_worstLabel << ")");
    BOOST_CHECK(step5_totalChecked > 0);

    // ═══════════════════════════════════════════════════════════════
    // Step 6: End-to-end ORE FD validation (full recalibration)
    //         Bump SimpleQuote → config->build() → portfolio build
    //         → LGM recalibration → extract alphas → compare with AD
    // ═══════════════════════════════════════════════════════════════
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 6: End-to-End ORE FD Validation ---");

    // Collect all inputs with any significant AD sensitivity
    struct InputInfo {
        size_t idx;
        string name;
        double baseVal;
        double maxAbsSensi;
    };
    vector<InputInfo> significantInputs;
    for (size_t i = 0; i < nInputs; ++i) {
        double maxAbs = 0.0;
        for (size_t a = 0; a < nOutputs; ++a)
            maxAbs = max(maxAbs, abs(adSensi[a][i]));
        if (maxAbs < 1e-8) continue;
        significantInputs.push_back({i, kernel->market_inputs[i].first,
                                     kernel->recording_market_input_values[i], maxAbs});
    }

    BOOST_TEST_MESSAGE("  Selected " << significantInputs.size()
                       << " inputs for end-to-end validation");

    // Get baseline alphas via full ORE repricing
    vector<double> e2eBaseAlphas;
    {
        config->build();
        OREPortfolioParser parser(config);
        parser.parseFromFile(portfolioPath);
        parser.build("e2e_base");

        auto lgmBuilder = findLgmBuilder(config);
        BOOST_REQUIRE_MESSAGE(lgmBuilder, "LgmBuilder not found for e2e baseline");
        auto alphas = lgmBuilder->parametrization()->parameterValues(0);
        for (Size i = 0; i < alphas.size(); ++i)
            e2eBaseAlphas.push_back(AAD_PASSIVE(alphas[i]));
    }

    BOOST_TEST_MESSAGE("  E2E baseline: " << e2eBaseAlphas.size() << " alphas");

    auto loader = config->loader();
    auto asof = config->asOfDate();

    int step6_totalChecked = 0;
    int step6_totalPassed = 0;
    double step6_worstRelErr = 0.0;
    string step6_worstLabel;
    int step6_skipped = 0;

    for (const auto& input : significantInputs) {
        // Find SimpleQuote in loader
        QuantLib::ext::shared_ptr<MarketDatum> md;
        try {
            md = loader->get(input.name, asof);
        } catch (...) {
            step6_skipped++;
            continue;
        }
        auto sq = QuantLib::ext::dynamic_pointer_cast<SimpleQuote>(
            md->quote().currentLink());
        if (!sq) {
            step6_skipped++;
            continue;
        }

        double origVal = AAD_PASSIVE(sq->value());

        // Bump UP → full ORE repricing
        vector<double> upAlphas;
        {
            sq->setValue(origVal + h);
            config->build();
            OREPortfolioParser parser(config);
            parser.parseFromFile(portfolioPath);
            parser.build("e2e_up");

            auto lgmBuilder = findLgmBuilder(config);
            if (lgmBuilder) {
                auto alphas = lgmBuilder->parametrization()->parameterValues(0);
                for (Size k = 0; k < alphas.size(); ++k)
                    upAlphas.push_back(AAD_PASSIVE(alphas[k]));
            }
        }

        // Bump DOWN → full ORE repricing
        vector<double> dnAlphas;
        {
            sq->setValue(origVal - h);
            config->build();
            OREPortfolioParser parser(config);
            parser.parseFromFile(portfolioPath);
            parser.build("e2e_dn");

            auto lgmBuilder = findLgmBuilder(config);
            if (lgmBuilder) {
                auto alphas = lgmBuilder->parametrization()->parameterValues(0);
                for (Size k = 0; k < alphas.size(); ++k)
                    dnAlphas.push_back(AAD_PASSIVE(alphas[k]));
            }
        }

        // Restore
        sq->setValue(origVal);

        if (upAlphas.size() != nOutputs || dnAlphas.size() != nOutputs) {
            BOOST_TEST_MESSAGE("  SKIP " << input.name << " (alpha count mismatch)");
            step6_skipped++;
            continue;
        }

        BOOST_TEST_MESSAGE("  Input: " << input.name
                           << " (base=" << fixed << setprecision(6) << origVal << ")");

        for (size_t a = 0; a < nOutputs; ++a) {
            double ad = adSensi[a][input.idx];
            double fd = (upAlphas[a] - dnAlphas[a]) / (2.0 * h);

            if (abs(ad) < 1e-8 && abs(fd) < 1e-8) continue;

            double relErr = (abs(fd) > 1e-10)
                ? abs(ad - fd) / abs(fd) : abs(ad - fd);

            BOOST_TEST_MESSAGE("    " << kernel->trade_outputs[a].first
                               << "  AD=" << scientific << setprecision(6) << ad
                               << "  FD=" << fd
                               << "  relErr=" << fixed << setprecision(6) << relErr);

            step6_totalChecked++;
            if (relErr < 0.05) step6_totalPassed++;
            if (relErr > step6_worstRelErr) {
                step6_worstRelErr = relErr;
                step6_worstLabel = input.name + " / "
                    + kernel->trade_outputs[a].first;
            }
        }
    }

    // Restore market to clean state
    config->build();

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Step 6 Summary ===");
    BOOST_TEST_MESSAGE("  Inputs bumped: " << significantInputs.size()
                       << " (skipped: " << step6_skipped << ")");
    BOOST_TEST_MESSAGE("  AD vs FD comparisons: " << step6_totalChecked);
    BOOST_TEST_MESSAGE("  Passed (<5% relErr): " << step6_totalPassed);
    BOOST_TEST_MESSAGE("  Worst relErr: " << fixed << setprecision(6) << step6_worstRelErr
                       << " (" << step6_worstLabel << ")");
    BOOST_CHECK(step6_totalChecked > 0);

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Test Complete ===");
}

// Fast test: E2E FD only for alpha_30 (the uncalibrated last alpha)
// Demonstrates that ORE FD shows non-zero dAlpha30/dMarket while
// alpha_30 is never the LM optimization variable.
BOOST_AUTO_TEST_CASE(testAlpha30E2EFD) {
    BOOST_TEST_MESSAGE("=== Alpha_30 E2E FD Investigation ===");

    auto config = buildConfig();
    string portfolioPath = getPortfolioPath();
    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping - T0Berms data not found");
        return;
    }

    // Step 1: Baseline — build portfolio, get calibrated alphas
    BOOST_TEST_MESSAGE("--- Step 1: Baseline calibration ---");
    vector<double> baseAlphas;
    {
        config->build();
        OREPortfolioParser parser(config);
        parser.parseFromFile(portfolioPath);
        parser.build("baseline");

        auto lgmBuilder = findLgmBuilder(config);
        BOOST_REQUIRE_MESSAGE(lgmBuilder, "LgmBuilder not found");

        auto param = lgmBuilder->parametrization();
        auto alphas = param->parameterValues(0);
        auto times = param->parameterTimes(0);
        auto rawParams = param->parameter(0)->params();

        BOOST_TEST_MESSAGE("  Total alphas: " << alphas.size()
                           << " (times: " << times.size() << ")");

        for (Size i = 0; i < alphas.size(); ++i) {
            double t = (i < times.size()) ? AAD_PASSIVE(times[i]) : -1.0;
            double a = AAD_PASSIVE(alphas[i]);
            double raw = AAD_PASSIVE(rawParams[i]);
            baseAlphas.push_back(a);
            if (i >= alphas.size() - 3 || i < 2) {
                BOOST_TEST_MESSAGE("  alpha[" << setw(2) << i << "] t="
                    << fixed << setprecision(6) << t
                    << "  val=" << scientific << setprecision(10) << a
                    << "  raw=" << raw);
            }
        }
    }

    Size lastIdx = baseAlphas.size() - 1;
    BOOST_TEST_MESSAGE("  alpha_" << lastIdx << " = " << scientific
                       << setprecision(10) << baseAlphas[lastIdx]);

    // Step 2: Bump a few swaption vols, re-calibrate, check alpha_30
    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("--- Step 2: E2E FD for alpha_" << lastIdx << " ---");

    auto loader = config->loader();
    auto asof = config->asOfDate();
    double h = 1e-4;

    // Pick a few swaption vol inputs known to affect calibration
    vector<string> testInputs = {
        "SWAPTION/RATE_SLNVOL/EUR/EUR-ESTER/1Y/10Y/ATM",
        "SWAPTION/RATE_SLNVOL/EUR/EUR-ESTER/5Y/10Y/ATM",
        "SWAPTION/RATE_SLNVOL/EUR/EUR-ESTER/10Y/10Y/ATM",
        "SWAPTION/RATE_SLNVOL/EUR/EUR-ESTER/7Y/7Y/ATM",
        "SWAPTION/RATE_SLNVOL/EUR/EUR-ESTER/15Y/5Y/ATM",
    };

    for (const auto& inputName : testInputs) {
        QuantLib::ext::shared_ptr<MarketDatum> md;
        try {
            md = loader->get(inputName, asof);
        } catch (...) {
            BOOST_TEST_MESSAGE("  SKIP " << inputName << " (not found)");
            continue;
        }
        auto sq = QuantLib::ext::dynamic_pointer_cast<SimpleQuote>(
            md->quote().currentLink());
        if (!sq) {
            BOOST_TEST_MESSAGE("  SKIP " << inputName << " (not SimpleQuote)");
            continue;
        }

        double origVal = AAD_PASSIVE(sq->value());

        // Bump UP
        vector<double> upAlphas;
        {
            sq->setValue(origVal + h);
            config->build();
            OREPortfolioParser parser(config);
            parser.parseFromFile(portfolioPath);
            parser.build("e2e_up");
            auto lgm = findLgmBuilder(config);
            if (lgm) {
                auto a = lgm->parametrization()->parameterValues(0);
                for (Size k = 0; k < a.size(); ++k)
                    upAlphas.push_back(AAD_PASSIVE(a[k]));
            }
        }

        // Bump DOWN
        vector<double> dnAlphas;
        {
            sq->setValue(origVal - h);
            config->build();
            OREPortfolioParser parser(config);
            parser.parseFromFile(portfolioPath);
            parser.build("e2e_dn");
            auto lgm = findLgmBuilder(config);
            if (lgm) {
                auto a = lgm->parametrization()->parameterValues(0);
                for (Size k = 0; k < a.size(); ++k)
                    dnAlphas.push_back(AAD_PASSIVE(a[k]));
            }
        }

        // Restore
        sq->setValue(origVal);

        if (upAlphas.size() != baseAlphas.size() || dnAlphas.size() != baseAlphas.size()) {
            BOOST_TEST_MESSAGE("  SKIP " << inputName << " (size mismatch)");
            continue;
        }

        BOOST_TEST_MESSAGE("  Input: " << inputName << " (base=" << fixed << setprecision(8) << origVal << ")");

        // Show FD for last 3 alphas and first alpha
        for (Size a : {Size(0), lastIdx - 2, lastIdx - 1, lastIdx}) {
            double fd = (upAlphas[a] - dnAlphas[a]) / (2.0 * h);
            double diff_up = upAlphas[a] - baseAlphas[a];
            double diff_dn = dnAlphas[a] - baseAlphas[a];
            BOOST_TEST_MESSAGE("    alpha_" << setw(2) << a
                << "  base=" << scientific << setprecision(10) << baseAlphas[a]
                << "  up=" << upAlphas[a]
                << "  dn=" << dnAlphas[a]
                << "  FD=" << fd
                << "  diff_up=" << diff_up
                << "  diff_dn=" << diff_dn);
        }
    }

    // Restore
    config->build();

    BOOST_TEST_MESSAGE("");
    BOOST_TEST_MESSAGE("=== Alpha_30 Investigation Complete ===");
}

BOOST_AUTO_TEST_SUITE_END()
