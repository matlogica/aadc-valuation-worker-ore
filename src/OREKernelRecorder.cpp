/*
 * AADC Live Risk ORE Kernel Recorder - Implementation
 */

#include <orea/aadc/OREKernelRecorder.hpp>
#include <orea/aadc/OREConfig.hpp>
#include <orea/aadc/core/AADCPricingWorkerT.hpp>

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
OREKernelRecorder::record(const OREPortfolioParser& parser) {
    QL_REQUIRE(parser.hasParsedPortfolio(), "OREKernelRecorder::record: no portfolio parsed");
    QL_REQUIRE(parser.isBuilt(), "OREKernelRecorder::record: portfolio must be built first");
    return recordImpl(parser.trades());
}

// ═══════════════════════════════════════════════════════════════════════════
// Internal Implementation
// ═══════════════════════════════════════════════════════════════════════════

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
OREKernelRecorder::recordImpl(
    const std::map<std::string, QuantLib::ext::shared_ptr<ore::data::Trade>>& trades) {

    auto res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();

    res->aadc_func->setOption(aadc::AADC_MaxNumVariables, options_.maxNumVariables);

    res->aadc_func->startRecording();

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    registry.task = AADCTaskIncrementalPricing;

    try {
        // Price all trades and mark NPVs as outputs
        for (const auto& [tradeId, trade] : trades) {
            if (!trade->instrument()) {
                continue;
            }

            try {
                Real npv = trade->instrument()->NPV();
                auto outputRef = npv.markAsOutput();
                registry.outputs.push_back({tradeId, outputRef});

                if (options_.verbose) {
                    std::cout << "  NPV(" << tradeId << ") = " << npv << std::endl;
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
