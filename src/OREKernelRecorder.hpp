/*
 * AADC Live Risk ORE Kernel Recorder
 *
 * Wrapper for AADC kernel recording from ORE portfolios.
 * Encapsulates the logic of iterating over trades, calling NPV(),
 * and collecting AADC inputs/outputs.
 */

#pragma once

#include <orea/aadc/AADCT0Kernel.hpp>
#include "OREPortfolioParser.hpp"
#include "AADCScenarioSimMarket.hpp"

#include <ored/portfolio/portfolio.hpp>

#include <ql/shared_ptr.hpp>

#include <string>

namespace ore::analytics {

// Forward declaration
class OREConfig;

//! Kernel recorder for ORE portfolios
/*!
 * OREKernelRecorder encapsulates the AADC kernel recording process for ORE
 * portfolios. It handles:
 * - Starting/stopping AADC recording
 * - Iterating over trades and computing NPVs
 * - Collecting market inputs from the AADC registry
 * - Building the kernel workspace and runner
 *
 * This enables the generic AADCPricingWorker template to work with
 * ORE-specific kernel recording through a standardized interface.
 *
 * Usage:
 * \code
 * OREKernelRecorder recorder(config);
 * auto kernel = recorder.record(portfolio);
 * // or
 * auto kernel = recorder.record(portfolioParser);
 * \endcode
 */
class OREKernelRecorder {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Configuration
    // ═══════════════════════════════════════════════════════════════════

    //! Configuration options for kernel recording
    struct Options {
        //! Maximum number of AADC variables (default: 100MB worth)
        size_t maxNumVariables = 100 * 1024 * 1024;

        //! Context string for logging
        std::string context = "OREKernelRecorder::record";

        //! Whether to print NPVs during recording
        bool verbose = true;

        //! Whether to print warnings from AADC registry
        bool printWarnings = true;

        bool just_price = false;

        //! Record through ScenarioSimMarket for ORE-compatible bucket sensitivities
        bool useSimMarket = false;
    };

    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    //! Construct with OREConfig reference
    /*!
     * \param config OREConfig (not currently used, but available for future extensions)
     */
    explicit OREKernelRecorder(const QuantLib::ext::shared_ptr<OREConfig>& config);

    //! Construct with options
    OREKernelRecorder(const QuantLib::ext::shared_ptr<OREConfig>& config, const Options& options);

    // ═══════════════════════════════════════════════════════════════════
    // Recording
    // ═══════════════════════════════════════════════════════════════════

    //! Record kernel from a Portfolio
    /*!
     * \param portfolio Built portfolio with pricing engines attached
     * \return Recorded AADC kernel, or nullptr on failure
     */
    QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
    record(const QuantLib::ext::shared_ptr<ore::data::Portfolio>& portfolio);

    //! Record kernel from an OREPortfolioParser
    /*!
     * Builds the portfolio (if not already built) inside the recording session,
     * so that engine construction (LGM calibration, discount curve access, etc.)
     * is captured in the AADC graph.
     *
     * \param parser Portfolio parser (build() will be called during recording if needed)
     * \return Recorded AADC kernel, or nullptr on failure
     */
    QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
    record(OREPortfolioParser& parser);

    // ═══════════════════════════════════════════════════════════════════
    // Options
    // ═══════════════════════════════════════════════════════════════════

    //! Get current options
    const Options& options() const { return options_; }

    //! Set options
    void setOptions(const Options& options) { options_ = options; }

    //! Set verbose mode
    void setVerbose(bool verbose) { options_.verbose = verbose; }

    //! Set context string for logging
    void setContext(const std::string& context) { options_.context = context; }

    //! Get the AADCScenarioSimMarket used during recording (only available after record() with useSimMarket=true)
    const QuantLib::ext::shared_ptr<AADCScenarioSimMarket>& simMarket() const { return simMarket_; }

    //! Get trade NPV currencies recorded during last record() call (tradeId → currency code)
    const std::map<std::string, std::string>& tradeCurrencies() const { return tradeCurrencies_; }

    //! Get FX rates used during recording for non-base-currency trades (tradeId → FX rate)
    const std::map<std::string, double>& tradeFxRates() const { return tradeFxRates_; }

private:
    //! Internal recording implementation
    QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
    recordImpl(const std::map<std::string, QuantLib::ext::shared_ptr<ore::data::Trade>>& trades);

    //! OREConfig reference (for future use)
    QuantLib::ext::shared_ptr<OREConfig> config_;

    //! Recording options
    Options options_;

    //! AADCScenarioSimMarket used during recording (when useSimMarket=true)
    QuantLib::ext::shared_ptr<AADCScenarioSimMarket> simMarket_;

    //! Trade NPV currencies from last recording (tradeId → currency code)
    std::map<std::string, std::string> tradeCurrencies_;

    //! FX rates used during recording for non-base-currency trades (tradeId → FX rate)
    std::map<std::string, double> tradeFxRates_;
};

} // namespace ore::analytics
