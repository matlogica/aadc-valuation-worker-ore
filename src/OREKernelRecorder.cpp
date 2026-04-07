/*
 * AADC Live Risk ORE Kernel Recorder - Implementation
 */

#include "OREKernelRecorder.hpp"
#include "OREConfig.hpp"
#include "AADCMarket.hpp"
#include <AADCPricingWorkerT.hpp>
#include <chrono>

#include <aadc/computeblocks/KernelRunner.hpp>

#include <ql/errors.hpp>

#include <iostream>
#include <sstream>

namespace ore::analytics {

// ═══════════════════════════════════════════════════════════════════════════
// Constructor
// ═══════════════════════════════════════════════════════════════════════════

OREKernelRecorder::OREKernelRecorder(const QuantLib::ext::shared_ptr<OREConfig>& config)
    : config_(config) {
    // Config is optional for now, may be used for future extensions
}

OREKernelRecorder::OREKernelRecorder(const QuantLib::ext::shared_ptr<OREConfig>& config,
                                     const Options& options)
    : config_(config), options_(options) {
}

// ═══════════════════════════════════════════════════════════════════════════
// Recording
// ═══════════════════════════════════════════════════════════════════════════

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
OREKernelRecorder::record(const QuantLib::ext::shared_ptr<ore::data::Portfolio>& portfolio) {
    QL_REQUIRE(portfolio, "OREKernelRecorder::record: portfolio cannot be null");
    return recordImpl(portfolio->trades());
}

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
OREKernelRecorder::record(OREPortfolioParser& parser) {
    QL_REQUIRE(parser.hasParsedPortfolio(), "OREKernelRecorder::record: no portfolio parsed");

    // Reset market for fresh lazy build inside recording.
    // This creates a new TodaysMarket (cheap in lazy mode) so that curve/vol
    // construction happens during recording, allowing AADCLoader to mark quotes.

    config_->resetMarketForRecording();

    auto res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();

    res->aadc_func->setOption(aadc::AADC_UseCompressedCode, 0);

    res->aadc_func->startRecording();
    AADCDebugStart();

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskIncrementalPricing;
    registry.aadc_kernel = res->aadc_func;

    // Market used for FX conversion during pricing
    QuantLib::ext::shared_ptr<Market> pricingMarket = config_->market();
    bool useSimMarketFx = false;

    try {
        QuantLib::ext::shared_ptr<AADCScenarioSimMarket> simMarket;

        if (options_.useSimMarket) {
            auto ssmParams = config_->simMarketParams();
            QL_REQUIRE(ssmParams, options_.context << ": useSimMarket=true but simMarketParams not loaded");

            auto fallbackConfig = config_->iborFallbackConfig()
                ? config_->iborFallbackConfig()
                : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig());

            // Build SimMarket INSIDE recording.
            // This triggers TodaysMarket lazy curve build on tape.
            // SimMarket wraps curves with SpreadedDiscountCurve (base=1.0 spreads).
            // Must use pricing configuration (e.g. "xois") so SimMarket's base curves
            // match what EngineFactory uses — otherwise EUR gets EUR-ESTER (default)
            // instead of EUR-IN-USD (xois), causing ~0.9% NPV mismatch.
            std::string simMarketConfig = Market::defaultConfiguration;
            {
                auto confIt = config_->marketConfigurations().find(ore::data::MarketContext::pricing);
                if (confIt != config_->marketConfigurations().end())
                    simMarketConfig = confIt->second;
            }

            if (options_.verbose)
                std::cout << options_.context << ": Building ScenarioSimMarket inside recording"
                          << " (config=" << simMarketConfig << ")..." << std::endl;

            auto t0 = std::chrono::steady_clock::now();

            simMarket = QuantLib::ext::make_shared<AADCScenarioSimMarket>(
                config_->market(),
                ssmParams,
                simMarketConfig,
                *config_->curveConfigs(),
                *config_->todaysMarketParams(),
                /*continueOnError=*/false,
                /*useSpreadedTermStructures=*/true,
                /*cacheSimData=*/false,
                /*allowPartialScenarios=*/false,
                fallbackConfig);

            auto t1 = std::chrono::steady_clock::now();
            if (options_.verbose)
                std::cout << options_.context << ": SimMarket built in "
                          << std::chrono::duration<double>(t1-t0).count() << "s" << std::endl;

            // Mark all SimMarket spread quotes as AADC inputs.
            size_t nSimInputs = 0;
            for (const auto& [rfKey, quote] : simMarket->simData()) {
                std::ostringstream oss;
                oss << rfKey;
                std::string name = oss.str();
                Real val = quote->value();
                val = aadcRegisterMarketInput(val, name, AADCInputQuote, 0.0);
                quote->setValue(val);
                nSimInputs++;
            }

            auto t2 = std::chrono::steady_clock::now();
            if (options_.verbose)
                std::cout << options_.context << ": Marked " << nSimInputs
                          << " SimMarket spread quotes as AADC inputs ("
                          << std::chrono::duration<double>(t2-t1).count() << "s)" << std::endl;

            // Build EngineFactory with SimMarket for portfolio pricing
            auto aadcSimMarket = QuantLib::ext::make_shared<AADCMarket>(simMarket);
            auto simEngineFactory = QuantLib::ext::make_shared<EngineFactory>(
                config_->pricingEngineData(),
                aadcSimMarket,
                config_->marketConfigurations(),
                config_->refDataManager(),
                fallbackConfig);

            auto t3 = std::chrono::steady_clock::now();
            if (options_.verbose)
                std::cout << options_.context << ": EngineFactory built ("
                          << std::chrono::duration<double>(t3-t2).count() << "s)" << std::endl;

            parser.buildWithFactory(simEngineFactory, options_.context);

            auto t4 = std::chrono::steady_clock::now();
            if (options_.verbose)
                std::cout << options_.context << ": Portfolio priced ("
                          << std::chrono::duration<double>(t4-t3).count() << "s)" << std::endl;
            simMarket_ = simMarket;
            pricingMarket = simMarket;
            useSimMarketFx = true;
        } else {
            // Default path: build trades with TodaysMarket engine factory
            if (!parser.isBuilt()) {
                parser.build(options_.context);
            }
        }

        // Price all trades and mark NPVs as outputs
        tradeCurrencies_.clear();
        tradeFxRates_.clear();
        for (const auto& [tradeId, trade] : parser.trades()) {
            if (!trade->instrument()) {
                continue;
            }

            try {
                Real npv = trade->instrument()->NPV();
                // Convert to base currency if trade currency differs
                std::string tradeCcy = trade->npvCurrency();
                std::string baseCcy = config_->baseCurrency();
                tradeCurrencies_[tradeId] = tradeCcy.empty() ? baseCcy : tradeCcy;
                if (!tradeCcy.empty() && tradeCcy != baseCcy) {
                    if (useSimMarketFx) {
                        // SimMarket mode: use fxRateImpl() to bypass AADCQuote wrapping.
                        // Market::fxRate() wraps in AADCQuote which calls markAsInput() and
                        // severs the tape connection to SimMarket's DerivedQuote(spread * v),
                        // making the FXSpot spread quote adjoint zero. fxRateImpl() returns
                        // the FxRateQuote (spot adjusted for T+2 settlement) without AADCQuote
                        // wrapping, matching ORE's NPVCalculator which also uses fxRate().
                        auto fxQuote = pricingMarket->fxRateImpl(tradeCcy + baseCcy);
                        Real fxVal = fxQuote->value();
                        tradeFxRates_[tradeId] = fxVal.val;
                        npv = npv * fxVal;
                    } else {
                        auto fxQuote = pricingMarket->fxRate(tradeCcy + baseCcy);
                        Real fxVal = fxQuote->value();
                        tradeFxRates_[tradeId] = fxVal.val;
                        npv = npv * fxVal;
                    }
                }
                double npvPassive = npv.val;
                bool npvIsRandom = CAAD_iVarIsRandom(&npv.val);
                auto outputRef = npv.markAsOutput();
                registry.outputs.push_back({tradeId, outputRef});

                if (options_.verbose) {
                    std::cout << "  NPV(" << tradeId << ") = " << npvPassive
                              << " " << baseCcy
                              << " [random=" << (npvIsRandom ? "Y" : "N") << "]"
                              << std::endl;
                }
            } catch (const std::exception& e) {
                if (options_.verbose) {
                    std::cout << "  NPV(" << tradeId << "): ERROR (" << e.what() << ")" << std::endl;
                }
            }
        }

    } catch (std::exception& e) {
        std::cout << options_.context << " error: " << e.what() << std::endl;
        AADCDebugStop();
        res->aadc_func->stopRecording();
        return nullptr;
    }

    AADCDebugStop();
    res->aadc_func->stopRecording();

    // Print block tree for diagnostics
    if (options_.verbose) {
        std::cout << options_.context << ": Block tree:" << std::endl;
        aadc::printBlocks(res->aadc_func->getTopBlock());
    }

    // Collect statistics
    res->num_active_to_passive = res->aadc_func->getPassiveWarnings().size();

    std::stringstream ss;
    res->aadc_func->printPassiveExtractLocations(ss, options_.context.c_str());
    res->active_to_passive_locs = ss.str();
    if (options_.verbose) {
        std::cout << res->active_to_passive_locs << std::endl;
    }
    ss.str("");
    res->aadc_func->outOpStats(ss, options_.context.c_str());
    res->ops_stats = ss.str();
    ss.str("");
    res->aadc_func->outStats(ss, options_.context.c_str());
    res->rec_stats = ss.str();

    // Collect inputs and outputs
    res->market_inputs = registry.inputs;
    res->recording_market_input_values = registry.input_values;
    res->recording_market_input_times = registry.input_times;

    // Convert AADCMarketInputType to aadc_liverisk::MarketInputType
    res->recording_market_input_types.reserve(registry.input_types.size());
    for (auto t : registry.input_types) {
        res->recording_market_input_types.push_back(
            static_cast<aadc_liverisk::MarketInputType>(static_cast<int>(t)));
    }

    // Verify all market input vectors have the same size
    QL_REQUIRE(res->market_inputs.size() == res->recording_market_input_values.size() &&
               res->market_inputs.size() == res->recording_market_input_times.size() &&
               res->market_inputs.size() == res->recording_market_input_types.size(),
               options_.context << ": market input vector size mismatch - "
               << "inputs=" << res->market_inputs.size()
               << " values=" << res->recording_market_input_values.size()
               << " times=" << res->recording_market_input_times.size()
               << " types=" << res->recording_market_input_types.size());

    if (options_.verbose) {
        std::cout << options_.context << ": " << res->market_inputs.size() << " market inputs" << std::endl;
    }

    res->trade_outputs = registry.outputs;

    if (options_.verbose) {
        std::cout << options_.context << ": " << res->trade_outputs.size() << " trade outputs" << std::endl;
    }

    // Print warnings
    if (options_.printWarnings) {
        for (const auto& w : registry.warnings) {
            std::cout << "Warning: " << w << std::endl;
        }
    }

    // Initialize weights
    res->trade_weights.resize(res->trade_outputs.size(), 1.0);

    // Build workspace and kernel runner
    res->ws = res->aadc_func->createWorkSpace();
    res->kernel_runner = QuantLib::ext::make_shared<aadc::KernelRunner>(res->aadc_func, res->ws);
    res->kernel_runner->top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    res->kernel_runner->top_context.use_prev_solution = true;

    return res;
}

// ═══════════════════════════════════════════════════════════════════════════
// Internal Implementation
// ═══════════════════════════════════════════════════════════════════════════

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
OREKernelRecorder::recordImpl(
    const std::map<std::string, QuantLib::ext::shared_ptr<ore::data::Trade>>& trades) {

    auto res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();

    res->aadc_func->setOption(aadc::AADC_UseCompressedCode, 0);

    res->aadc_func->startRecording();

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskIncrementalPricing;

    try {
        // Price all trades and mark NPVs as outputs
        tradeCurrencies_.clear();
        tradeFxRates_.clear();
        for (const auto& [tradeId, trade] : trades) {
            if (!trade->instrument()) {
                continue;
            }

            try {
                Real npv = trade->instrument()->NPV();
                // Convert to base currency if trade currency differs
                std::string tradeCcy = trade->npvCurrency();
                std::string baseCcy = config_->baseCurrency();
                tradeCurrencies_[tradeId] = tradeCcy.empty() ? baseCcy : tradeCcy;
                if (!tradeCcy.empty() && tradeCcy != baseCcy) {
                    auto fxQuote = config_->market()->fxRate(tradeCcy + baseCcy);
                    Real fxVal = fxQuote->value();
                    tradeFxRates_[tradeId] = fxVal.val;
                    npv = npv * fxVal;
                }
                double npvPassive = npv.val;
                bool npvIsRandom = CAAD_iVarIsRandom(&npv.val);
                auto outputRef = npv.markAsOutput();
                registry.outputs.push_back({tradeId, outputRef});

                if (options_.verbose) {
                    std::cout << "  NPV(" << tradeId << ") = " << npvPassive
                              << " " << baseCcy
                              << " [random=" << (npvIsRandom ? "Y" : "N") << "]"
                              << std::endl;
                }
            } catch (const std::exception& e) {
                if (options_.verbose) {
                    std::cout << "  NPV(" << tradeId << "): ERROR (" << e.what() << ")" << std::endl;
                }
            }
        }

    } catch (std::exception& e) {
        std::cout << options_.context << " error: " << e.what() << std::endl;
        res->aadc_func->stopRecording();
        return nullptr;
    }

    res->aadc_func->stopRecording();

    // Collect statistics
    res->num_active_to_passive = res->aadc_func->getPassiveWarnings().size();

    std::stringstream ss;
    res->aadc_func->printPassiveExtractLocations(ss, options_.context.c_str());
    res->active_to_passive_locs = ss.str();
    ss.str("");
    res->aadc_func->outOpStats(ss, options_.context.c_str());
    res->ops_stats = ss.str();
    ss.str("");
    res->aadc_func->outStats(ss, options_.context.c_str());
    res->rec_stats = ss.str();

    // Collect inputs and outputs
    res->market_inputs = registry.inputs;
    res->recording_market_input_values = registry.input_values;
    res->recording_market_input_times = registry.input_times;

    // Convert AADCMarketInputType to aadc_liverisk::MarketInputType
    res->recording_market_input_types.reserve(registry.input_types.size());
    for (auto t : registry.input_types) {
        res->recording_market_input_types.push_back(
            static_cast<aadc_liverisk::MarketInputType>(static_cast<int>(t)));
    }

    // Verify all market input vectors have the same size
    QL_REQUIRE(res->market_inputs.size() == res->recording_market_input_values.size() &&
               res->market_inputs.size() == res->recording_market_input_times.size() &&
               res->market_inputs.size() == res->recording_market_input_types.size(),
               options_.context << ": market input vector size mismatch - "
               << "inputs=" << res->market_inputs.size()
               << " values=" << res->recording_market_input_values.size()
               << " times=" << res->recording_market_input_times.size()
               << " types=" << res->recording_market_input_types.size());

    if (options_.verbose) {
        std::cout << options_.context << ": " << res->market_inputs.size() << " market inputs" << std::endl;
    }

    res->trade_outputs = registry.outputs;

    if (options_.verbose) {
        std::cout << options_.context << ": " << res->trade_outputs.size() << " trade outputs" << std::endl;
    }

    // Print warnings
    if (options_.printWarnings) {
        for (const auto& w : registry.warnings) {
            std::cout << "Warning: " << w << std::endl;
        }
    }

    // Initialize weights
    res->trade_weights.resize(res->trade_outputs.size(), 1.0);

    // Build workspace and kernel runner
    res->ws = res->aadc_func->createWorkSpace();
    res->kernel_runner = QuantLib::ext::make_shared<aadc::KernelRunner>(res->aadc_func, res->ws);
    res->kernel_runner->top_context.avx_use = aadc::ComputeBlockContext::AVXUse::SCALAR;
    res->kernel_runner->top_context.use_prev_solution = true;

    return res;
}

} // namespace ore::analytics
