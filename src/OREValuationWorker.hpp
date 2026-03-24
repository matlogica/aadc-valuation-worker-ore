/*
 * ORE Valuation Worker
 *
 * Type alias for AADCPricingWorkerT instantiated with ORE types.
 */

#pragma once

#include "AADCPricingWorkerT.hpp"  // from aadc_valuation_core include path

#include "AADCT0Kernel.hpp"
#include "OREConfig.hpp"
#include "OREPortfolioParser.hpp"
#include "OREKernelRecorder.hpp"

namespace ore {
namespace analytics {

using OREPricingWorkerT = aadc_liverisk::AADCPricingWorkerT<
    OREConfig,
    OREPortfolioParser,
    OREKernelRecorder,
    AADCT0LiveRiskKernel,
    AADCMarketInputType
>;

// ValuationWorker alias for Python bindings
using OREValuationWorker = OREPricingWorkerT;

} // namespace analytics
} // namespace ore
