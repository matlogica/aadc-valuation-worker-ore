#pragma once
#include <aadc/idouble.h>
#include <aadc/aadc.h>
#include <ql/AADCTask.hpp>
#include <AADCPricingWorkerT.hpp>

#include <ql/time/date.hpp>
#include <ql/shared_ptr.hpp>

#include <memory>
#include <tuple>
#include <vector>
#include <string>

namespace ore {
namespace analytics {
    class OREApp;
    class Parameters;
}
}

class AADCT0LiveRiskKernel {
    public:
        std::shared_ptr<aadc::AADCFunctions<__m256d>> aadc_func;

        int num_active_to_passive;
        std::string active_to_passive_locs;
        std::string ops_stats;
        std::string rec_stats;

        std::vector<std::pair<std::string, aadc::AADCArgument>> market_inputs;
        std::vector<double> recording_market_input_values; // DF values used during recording
        std::vector<double> recording_market_input_times;  // time-to-maturity for each DF
        std::vector<aadc_liverisk::MarketInputType> recording_market_input_types; // type of each input

        std::vector<std::pair<std::string, aadc::AADCResult>> trade_outputs;
        std::vector<double> trade_weights;

        std::vector<std::string> curve_names;
        std::vector<QuantLib::Date> curve_grid;
        std::vector<std::vector<aadc::AADCResult>> curve_outputs;


        std::shared_ptr<aadc::KernelRunner> kernel_runner;
        std::shared_ptr<aadc::AADCWorkSpace<__m256d>> ws;

        double kernel_time_sec;

        //! Set market input value by index (for template compatibility)
        void setInputValue(size_t index, double value);

        //! Run forward pass and return trade NPVs (for template compatibility)
        std::vector<double> runForward() const;

        //! Run reverse (adjoint) pass with output seeds (for template compatibility)
        void runReverse(const std::vector<double>& outputSeeds);

        //! Get sensitivity of outputs w.r.t. a market input (after runReverse)
        double getSensitivity(size_t inputIndex) const;
    };

namespace ore {
namespace analytics {

//! Record an AADC T0 pricing kernel from a configured OREApp
QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel> recordAADCt0Kernel(OREApp& oreApp);

//! Price an incremental portfolio using the existing market from a previously run OREApp
/*!
 * \param oreApp Reference to an OREApp that has already been run
 * \param tradesXml XML string containing the portfolio to price (standard ORE portfolio format)
 * \return Vector of tuples: (tradeId, npv, currency, errorMessage)
 */
std::vector<std::tuple<std::string, double, std::string, std::string>>
priceIncrementalPortfolio(OREApp& oreApp, const std::string& tradesXml);

//! Record an AADC kernel for incremental pricing using existing market
/*!
 * Wraps priceIncrementalPortfolio with AADC recording. Discount factors are
 * marked as inputs (via YieldTermStructure::discount) and NPVs as outputs.
 */
QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
recordIncrementalKernel(OREApp& oreApp, const std::string& tradesXml);

//! Record an AADC kernel for sensitivity: base scenario quotes -> DFs + FX rates
/*!
 * Builds TodaysMarket from files (no run() needed), then constructs ScenarioSimMarket
 * and records the AADC kernel mapping base scenario quotes to discount factors and FX rates.
 * \param oreApp Reference to an OREApp (params and inputs must be initialized)
 * \param simMarketFile Path to the sensitivity sim market XML file
 * \param sensiScenarioFile Path to the sensitivity scenario data XML file
 * \param params The Parameters object (needed to build CSVLoader for market data)
 */
QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
recordSensitivityKernel(OREApp& oreApp, const std::string& simMarketFile, const std::string& sensiScenarioFile,
                        const QuantLib::ext::shared_ptr<Parameters>& params);

} // namespace analytics
} // namespace ore
