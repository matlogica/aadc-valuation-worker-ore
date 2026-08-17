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

#include <orea/app/cleanupsingletons.hpp>
#include <orea/app/oreapp.hpp>
#include <orea/app/structuredanalyticserror.hpp>
#include <orea/app/structuredanalyticswarning.hpp>
#include "AADCT0Kernel.hpp"

#include <ql/AADCTask.hpp>
#include <ored/portfolio/portfolio.hpp>
#include <ored/portfolio/enginedata.hpp>
#include <ored/portfolio/enginefactory.hpp>
#include <ored/configuration/conventions.hpp>

#include <ql/indexes/iborindex.hpp>

#include <boost/timer/timer.hpp>

#include <mutex>
#include <sstream>

using namespace std;
using namespace ore::data;

namespace ore {
namespace analytics {

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel> recordAADCt0Kernel(OREApp& oreApp) {

    // Only one thread at a time should call run
    static std::mutex _s_mutex;
    std::lock_guard<std::mutex> lock(_s_mutex);

    // Clean start, but leave Singletons intact after run is completed
    {
        CleanUpThreadLocalSingletons cleanupThreadLocalSingletons;
        CleanUpThreadGlobalSingletons cleanupThreadGloablSingletons;
        CleanUpLogSingleton cleanupLogSingleton(oreApp.clearLog_, true);
    }

    // Use inputs when available, otherwise try params
    if (oreApp.inputs_ != nullptr)
    oreApp.initFromInputs();
    else if (oreApp.params_ != nullptr)
    oreApp.initFromParams();
    else {
        ALOG("both inputs are empty");
        return nullptr;
    }

    ext::optional<bool> inc = Settings::instance().includeTodaysCashFlows();
    LOG("Global IncludeTodaysCashFlows is set " << (inc ? "true" : "false")
                                                << ", value: " << (inc ? (*inc ? "true" : "false") : "na"));

    QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel> res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();

    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();

    oreApp.runTimer_.start();

    // NG port: aadc-ng manages variable allocation dynamically; there is no
    // AADC_MaxNumVariables equivalent to pre-size.

    res->aadc_func->startRecording();
    AADCKernelInputOutputRegistryInstance().reset();
    AADCKernelInputOutputRegistryInstance().task = AADCTaskT0Pricing;

    try {
        oreApp.structuredLogger_->clear();
        oreApp.analytics();
    } catch (std::exception& e) {
        StructuredAnalyticsWarningMessage("OREApp::run()", "Error", e.what()).log();
        CONSOLE("Error: " << e.what());
        res->aadc_func->stopRecording();
        return nullptr;
    }

    idouble a(0.0);

    res->aadc_func->stopRecording();

//    aadc::printBlocks(res->aadc_func->getTopBlock());

    res->num_active_to_passive = res->aadc_func->getPassiveWarnings().size();

    std::stringstream ss;

    res->aadc_func->printPassiveExtractLocations(ss, "OREApp::run()");
    res->aadc_func->printPassiveExtractLocations(std::cout, "OREApp::run()");
    res->active_to_passive_locs = ss.str();

//    std::cout << "Locs: " << res->active_to_passive_locs << std::endl;
    ss.clear();
    res->aadc_func->outOpStats(ss, "OREApp::run()");
    res->ops_stats = ss.str();
    res->aadc_func->outStats(ss, "OREApp::run()");
    res->rec_stats = ss.str();

//    std::cout << res->rec_stats << std::endl;

    oreApp.runTimer_.stop();

    res->market_inputs = AADCKernelInputOutputRegistryInstance().inputs;
    res->recording_market_input_values = AADCKernelInputOutputRegistryInstance().input_values;
    res->recording_market_input_times = AADCKernelInputOutputRegistryInstance().input_times;
    std::cout << "Registered : " << res->market_inputs.size() << " market inputs" << std::endl;
    std::cout << "Registered : " << res->recording_market_input_values.size() << " market input values" << std::endl;

    res->trade_outputs = AADCKernelInputOutputRegistryInstance().outputs;

    std::cout << "Registered : " << res->trade_outputs.size() << " trade outputs" << std::endl;

    res->curve_grid = AADCKernelInputOutputRegistryInstance().curve_grid;

    for (const auto& it : AADCKernelInputOutputRegistryInstance().curves_outputs) {
        std::cout << "Curve: " << it.first << " has " << it.second.size() << " outputs" << std::endl;
        res->curve_names.push_back(it.first);
        res->curve_outputs.push_back(it.second);
    }

    // cache the error messages because we reset the loggers
    oreApp.errorMessages_ = oreApp.structuredLogger_->messages();

//    aadc::printBlocks(res->aadc_func->getTopBlock());

    res->ws = res->aadc_func->createWorkSpace();

    // NG port: aadc-ng issue #332 removed KernelRunner — the canonical replay
    // drive is aadc_func->forward(ws) / ->reverse(ws), which walks the
    // tape-owned ComputeBlock tree itself, and the per-segment solver state the
    // runner used to cache now lives on the WORKSPACE. 1.x's top_context
    // (avx_use, use_prev_solution) has no NG equivalent: NG replay is scalar by
    // design, and SPECIALIZED solver blocks (Newton, Brent, LM) handle
    // warm-start internally.

//    std::cout << "Kernel time: " << res->kernel_time_sec << " sec" << std::endl;

    res->trade_weights.resize(res->trade_outputs.size(), 1.0);

    CONSOLE("run time: " << oreApp.runTimer_.format(boost::timer::default_places, "%w") << " sec");
    CONSOLE("ORE done.");
    LOG("ORE done.");
    return res;
}

//! Price an incremental portfolio using the existing market from a previously run OREApp
/*!
 * This function allows pricing new trades using the market data and curves already
 * built by a prior call to OREApp::run() or recordAADCt0Kernel(). This avoids the
 * overhead of reloading market data and rebuilding curves for each new trade.
 *
 * \param oreApp Reference to an OREApp that has already been run
 * \param tradesXml XML string containing the portfolio to price (standard ORE portfolio format)
 * \return Vector of tuples: (tradeId, npv, currency, errorMessage)
 *
 * Usage:
 * \code
 * OREApp app(...);
 * app.run();  // or recordAADCt0Kernel(app)
 *
 * std::string xml = R"(<Portfolio><Trade id="NewTrade">...</Trade></Portfolio>)";
 * auto results = priceIncrementalPortfolio(app, xml);
 * for (const auto& [tradeId, npv, ccy, err] : results) {
 *     std::cout << tradeId << ": " << npv << " " << ccy << std::endl;
 * }
 * \endcode
 */
std::vector<std::tuple<std::string, double, std::string, std::string>>
priceIncrementalPortfolio(OREApp& oreApp, const std::string& tradesXml) {

    std::vector<std::tuple<std::string, double, std::string, std::string>> results;

    // 1. Get the existing analytic with built market
    QuantLib::ext::shared_ptr<Analytic> analytic;
    std::set<std::string> analyticTypes = oreApp.getAnalyticTypes();

    // Try to find an analytic with a built market (PRICING, NPV, or any other)
    for (const auto& type : analyticTypes) {
        try {
            auto candidate = oreApp.getAnalytic(type);
            if (candidate && candidate->market()) {
                analytic = candidate;
                LOG("Using analytic type '" << type << "' for incremental pricing");
                break;
            }
        } catch (...) {
            continue;
        }
    }

    if (!analytic) {
        throw std::runtime_error("No analytic with built market found. Call run() first.");
    }

    // 2. Get the built market
    auto market = analytic->market();
    if (!market) {
        throw std::runtime_error("Market not built. Call run() first.");
    }

    // 3. Get inputs for engine factory configuration
    auto inputs = oreApp.getInputs();
    if (!inputs) {
        throw std::runtime_error("Inputs not available.");
    }

    // 4. Parse the trades XML into a new Portfolio
    auto portfolio = QuantLib::ext::make_shared<ore::data::Portfolio>();
    try {
        portfolio->fromXMLString(tradesXml);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("Failed to parse trades XML: ") + e.what());
    }

    if (portfolio->empty()) {
        LOG("No trades in portfolio XML, returning empty results");
        return results;
    }

    LOG("Parsed " << portfolio->size() << " trades from XML");

    // 5. Create EngineFactory with existing market
    QuantLib::ext::shared_ptr<ore::data::EngineData> engineData;
    if (inputs->pricingEngine()) {
        engineData = QuantLib::ext::make_shared<ore::data::EngineData>(*inputs->pricingEngine());
    } else {
        throw std::runtime_error("Pricing engine configuration not available.");
    }

    // Configure for simple NPV calculation
    engineData->globalParameters()["GenerateAdditionalResults"] = "false";
    engineData->globalParameters()["RunType"] = "NPV";

    std::map<ore::data::MarketContext, std::string> configurations;
    configurations[ore::data::MarketContext::irCalibration] = inputs->marketConfig("lgmcalibration");
    configurations[ore::data::MarketContext::fxCalibration] = inputs->marketConfig("fxcalibration");
    configurations[ore::data::MarketContext::pricing] = inputs->marketConfig("pricing");

    auto engineFactory = QuantLib::ext::make_shared<ore::data::EngineFactory>(
        engineData,
        market,
        configurations,
        inputs->refDataManager(),
        *inputs->iborFallbackConfig()
    );

    // 6. Build the portfolio (assigns pricing engines to trades)
    try {
        portfolio->build(engineFactory, "incrementalPricing", false);
    } catch (const std::exception& e) {
        LOG("Portfolio build failed: " << e.what());
        // Continue - individual trades may have failed but others might work
    }

    // 7. Calculate NPVs and return results
    for (const auto& [tradeId, trade] : portfolio->trades()) {
        try {
            if (!trade->instrument()) {
                results.push_back({tradeId, std::numeric_limits<double>::quiet_NaN(), "",
                                   "Trade has no instrument (build failed)"});
                continue;
            }

            Real npv = trade->instrument()->NPV();
            std::string ccy = trade->npvCurrency();

            auto& registry = AADCKernelInputOutputRegistryInstance();
            if (idouble::isRecording() && registry.task == AADCTaskIncrementalPricing) {
                auto npv_res = npv.markAsOutput();
                registry.outputs.push_back({tradeId, npv_res});
            }

            results.push_back({tradeId, npv.val, ccy, ""});

            LOG("Trade " << tradeId << ": NPV = " << npv.val << " " << ccy);

        } catch (const std::exception& e) {
            results.push_back({tradeId, std::numeric_limits<double>::quiet_NaN(), "", e.what()});
            LOG("Trade " << tradeId << " pricing failed: " << e.what());
        }
    }

    LOG("Incremental pricing completed: " << results.size() << " trades processed");

    return results;
}

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
recordIncrementalKernel(OREApp& oreApp, const std::string& tradesXml) {

    auto res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();

    // NG port: aadc-ng manages variable allocation dynamically; there is no
    // AADC_MaxNumVariables equivalent to pre-size.

    res->aadc_func->startRecording();
    AADCKernelInputOutputRegistryInstance().reset();
    AADCKernelInputOutputRegistryInstance().task = AADCTaskIncrementalPricing;

    try {
        priceIncrementalPortfolio(oreApp, tradesXml);
    } catch (std::exception& e) {
        CONSOLE("recordIncrementalKernel error: " << e.what());
        res->aadc_func->stopRecording();
        return nullptr;
    }

    res->aadc_func->stopRecording();

    res->num_active_to_passive = res->aadc_func->getPassiveWarnings().size();

    std::stringstream ss;
    res->aadc_func->printPassiveExtractLocations(ss, "recordIncrementalKernel");
    res->active_to_passive_locs = ss.str();
    ss.clear();
    res->aadc_func->outOpStats(ss, "recordIncrementalKernel");
    res->ops_stats = ss.str();
    res->aadc_func->outStats(ss, "recordIncrementalKernel");
    res->rec_stats = ss.str();

    res->aadc_func->outOpStats(std::cout, "recordIncrementalKernel");
    res->aadc_func->outStats(std::cout, "recordIncrementalKernel");

    // Collect inputs (discount factors marked via YieldTermStructure::discount)
    res->market_inputs = AADCKernelInputOutputRegistryInstance().inputs;
    res->recording_market_input_values = AADCKernelInputOutputRegistryInstance().input_values;
    res->recording_market_input_times = AADCKernelInputOutputRegistryInstance().input_times;
    std::cout << "Incremental kernel: " << res->market_inputs.size() << " discount factor inputs" << std::endl;

    // Collect outputs (NPVs marked in priceIncrementalPortfolio)
    res->trade_outputs = AADCKernelInputOutputRegistryInstance().outputs;
    std::cout << "Incremental kernel: " << res->trade_outputs.size() << " trade outputs" << std::endl;

    // Print any warnings
    for (const auto& w : AADCKernelInputOutputRegistryInstance().warnings) {
        std::cout << "Warning: " << w << std::endl;
    }

    res->trade_weights.resize(res->trade_outputs.size(), 1.0);

    // Build workspace and kernel runner
    res->ws = res->aadc_func->createWorkSpace();
    // NG port: aadc-ng issue #332 removed KernelRunner — the canonical replay
    // drive is aadc_func->forward(ws) / ->reverse(ws), which walks the
    // tape-owned ComputeBlock tree itself, and the per-segment solver state the
    // runner used to cache now lives on the WORKSPACE. 1.x's top_context
    // (avx_use, use_prev_solution) has no NG equivalent: NG replay is scalar by
    // design, and SPECIALIZED solver blocks (Newton, Brent, LM) handle
    // warm-start internally.

    return res;
}

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
recordSensitivityKernel(OREApp& oreApp, const std::string& simMarketFile, const std::string& sensiScenarioFile,
                        const QuantLib::ext::shared_ptr<Parameters>& params) {

    if (!oreApp.getInputs())
        oreApp.initFromParams();
    auto inputs = oreApp.getInputs();
    if (!inputs)
        throw std::runtime_error("Inputs not available after initFromParams().");

    Date asof = inputs->asof();
    Settings::instance().evaluationDate() = asof;

    auto todaysMarketParams = inputs->todaysMarketParams();
    auto curveConfigs = inputs->curveConfigs().get();
    auto iborFallbackConfig = inputs->iborFallbackConfig();
    if (!todaysMarketParams)
        throw std::runtime_error("TodaysMarketParameters not loaded. Check ore.xml setup/marketConfigFile.");
    if (!curveConfigs)
        throw std::runtime_error("CurveConfigurations not loaded. Check ore.xml setup/curveConfigFile.");

    InstrumentConventions::instance().setConventions(inputs->conventions());

    // 1. Build TodaysMarket OUTSIDE recording (quotes are NOT inputs)
    auto csvLoader = oreApp.buildCsvLoader(params);
    auto market = QuantLib::ext::make_shared<TodaysMarket>(
        asof, todaysMarketParams, csvLoader, curveConfigs,
        /*continueOnError=*/true, /*loadFixings=*/true, /*lazyBuild=*/false,
        inputs->refDataManager(), /*preserveQuoteLinkage=*/false,
        iborFallbackConfig ? iborFallbackConfig : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig()));

    std::cout << "recordSensitivityKernel: Built TodaysMarket for " << asof << std::endl;

    // 4. Build engine factory and price trades
    //    discount() calls automatically mark DFs as inputs via AADCTaskIncrementalPricing
    //    fxSpot()/fxRate() calls automatically mark FX as inputs via AADCQuote wrapper
    auto engineData = inputs->pricingEngine();
    if (!engineData)
        throw std::runtime_error("PricingEngineData not loaded.");

    auto engineFactory = QuantLib::ext::make_shared<EngineFactory>(
        engineData, market, std::map<MarketContext, string>(),
        inputs->refDataManager(), inputs->iborFallbackConfig() ? inputs->iborFallbackConfig() : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig()));

    // 2. Load portfolio
    auto portfolio = inputs->portfolio();
    if (!portfolio || portfolio->size() == 0) {
        throw std::runtime_error("Portfolio is empty or not loaded.");
    }
    std::cout << "recordSensitivityKernel: Loaded portfolio with " << portfolio->size() << " trades" << std::endl;

    // 3. Start AADC recording
    auto res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();
    // NG port: aadc-ng manages variable allocation dynamically; there is no
    // AADC_MaxNumVariables equivalent to pre-size.
    res->aadc_func->startRecording();

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskIncrementalPricing;  // Triggers DF input marking in YieldTermStructure::discount()

    try {

        portfolio->build(engineFactory, "recordSensitivityKernel", true);
        std::cout << "recordSensitivityKernel: Built portfolio instruments" << std::endl;

        // 6. Price all trades and mark NPVs as outputs
        size_t tradeCount = 0;
        for (const auto& [tradeId, trade] : portfolio->trades()) {
            try {
                Real npv = trade->instrument()->NPV();
                auto outputRef = npv.markAsOutput();
                registry.outputs.push_back({tradeId, outputRef});
                std::cout << "  NPV(" << tradeId << ") = " << npv << std::endl;
                ++tradeCount;
            } catch (const std::exception& e) {
                std::cout << "  NPV(" << tradeId << "): ERROR (" << e.what() << ")" << std::endl;
            }
        }

        std::cout << "recordSensitivityKernel: " << registry.inputs.size() << " inputs (DFs + FX)" << std::endl;
        std::cout << "recordSensitivityKernel: " << tradeCount << " trade NPVs as outputs" << std::endl;

    } catch (std::exception& e) {
        CONSOLE("recordSensitivityKernel error: " << e.what());
        res->aadc_func->stopRecording();
        return nullptr;
    }

    // 7. Stop recording
    res->aadc_func->stopRecording();

    res->num_active_to_passive = res->aadc_func->getPassiveWarnings().size();

    std::stringstream ss;
    res->aadc_func->printPassiveExtractLocations(ss, "recordSensitivityKernel");
    res->aadc_func->printPassiveExtractLocations(std::cout, "recordSensitivityKernel");
    res->active_to_passive_locs = ss.str();
    ss.clear();
    res->aadc_func->outOpStats(ss, "recordSensitivityKernel");
    res->ops_stats = ss.str();
    res->aadc_func->outStats(ss, "recordSensitivityKernel");
    res->rec_stats = ss.str();

    res->aadc_func->outOpStats(std::cout, "recordSensitivityKernel");
    res->aadc_func->outStats(std::cout, "recordSensitivityKernel");

    // Collect inputs and outputs
    res->market_inputs = registry.inputs;
    res->recording_market_input_values = registry.input_values;
    res->recording_market_input_times = registry.input_times;
    std::cout << "recordSensitivityKernel: " << res->market_inputs.size() << " total inputs" << std::endl;

    for (const auto& inp : res->market_inputs) {
        std::cout << " Input: " << inp.first << std::endl;
    }

    res->trade_outputs = registry.outputs;
    std::cout << "recordSensitivityKernel: " << res->trade_outputs.size() << " outputs" << std::endl;

    for (const auto& w : registry.warnings) {
        std::cout << "Warning: " << w << std::endl;
    }

    res->trade_weights.resize(res->trade_outputs.size(), 1.0);

    // Build workspace and kernel runner
    res->ws = res->aadc_func->createWorkSpace();
    // NG port: aadc-ng issue #332 removed KernelRunner — the canonical replay
    // drive is aadc_func->forward(ws) / ->reverse(ws), which walks the
    // tape-owned ComputeBlock tree itself, and the per-segment solver state the
    // runner used to cache now lives on the WORKSPACE. 1.x's top_context
    // (avx_use, use_prev_solution) has no NG equivalent: NG replay is scalar by
    // design, and SPECIALIZED solver blocks (Newton, Brent, LM) handle
    // warm-start internally.

    return res;
}

} // namespace analytics
} // namespace ore
