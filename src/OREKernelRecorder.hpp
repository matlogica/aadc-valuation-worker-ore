/*
 * AADC Live Risk ORE Kernel Recorder
 *
 * Wrapper for AADC kernel recording from ORE portfolios.
 * Encapsulates the logic of iterating over trades, calling NPV(),
 * and collecting AADC inputs/outputs.
 */

#pragma once

#include "AADCT0Kernel.hpp"
#include "OREPortfolioParser.hpp"
#include "AADCScenarioSimMarket.hpp"
#include "ThinRecordingMarket.hpp"
#include <ored/portfolio/enginefactory.hpp>

#include <ored/portfolio/portfolio.hpp>
#include <orea/scenario/scenario.hpp>   // RiskFactorKey
#include <map>
#include <set>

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

        //! Tolerate curve-build failures while constructing the SimMarket.
        //! ore.xml's own `continueOnError` asks for this, and a realistic market
        //! always contains objects that legitimately cannot build (FX vols with
        //! no expiry data, ProxySwaptionVolatility under a Dynamic matrix, ...).
        //! Stock ORE skips them; hard-coding `false` here aborted the whole run.
        bool continueOnError = false;

        //! Record the ORE cashflow report and mark flow amounts as AADC outputs.
        //! OFF by default. This is a RECORD-TIME decision: outputs are baked into
        //! the tape at stopRecording() and cannot be added to an existing kernel.
        bool recordCashflows = false;

        //! Passed straight to Trade::cashflows(..., includePastCashflows).
        bool includePastCashflows = false;

        //! Mark ONLY the SimMarket quotes this portfolio actually depends on.
        /*! The SimMarket risk-factor universe comes from simmarket.xml and is
            sized for the whole desk, not for the trades on THIS tape. Marking
            all of it makes every unused pillar a live tape leaf, which costs a
            setInputValue() per kernel per calculate(), a getSensitivity() read
            per trade, and keeps an otherwise constant-foldable curve alive.
            Measured on testdata/fxzero: 36 of 106 marked inputs carried any
            sensitivity at all; on testdata/irswap, 42 of 71.

            When true, ore::analytics::PortfolioAnalyser builds a THROWAWAY copy
            of the portfolio against a DependencyMarket to learn which
            (KeyType, name) curves are referenced, and the marking loop skips
            the rest — they stay passive doubles, so prices are unchanged and
            only the sensitivities that were structurally zero disappear.

            Filtering is at CURVE granularity ((keytype, name)); every pillar of
            a referenced curve is still marked. If the analysis throws for any
            reason the recorder falls back to marking everything, because an
            over-broad tape is slow while an under-broad one is silently wrong. */
        bool filterUnusedMarketInputs = false;

        //! Record against ThinRecordingMarket: DFs are the kernel inputs.
        /*! The real market is built ONCE, outside recording, and stays passive.
            A trade's DF requests are evaluated against it OFF TAPE and only the
            resulting scalars are marked. No curve, bootstrap or interpolation is
            recorded, so a tape holds the trade's own maths and nothing else.

            Sensitivities then come out w.r.t. TRADE DISCOUNT FACTORS. Mapping
            those back to market quotes is a separate dDF/dQuote Jacobian applied
            downstream — deliberately off the trade tape.

            Mutually exclusive with useSimMarket. */
        bool useThinMarket = false;


        //! Which amounts to mark (FlowFieldAmount | FlowFieldPresentValue | ...).
        uint8_t cashflowFields = aadc_liverisk::FlowFieldsDefault;

        //! Hard cap on rows per trade; 0 = unlimited. Guards against a
        //! pathological schedule blowing the tape. Exceeding it logs and truncates.
        size_t maxCashflowsPerTrade = 0;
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

    //! Number of cashflow rows captured in the last record() call (0 when disabled)
    size_t lastCashflowCount() const { return lastCashflowCount_; }
    size_t lastCashflowFailures() const { return lastCashflowFailures_; }

private:
    //! Internal recording implementation
    QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
    recordImpl(const std::map<std::string, QuantLib::ext::shared_ptr<ore::data::Trade>>& trades);

    //! Capture the ORE cashflow report and mark flow amounts as AADC outputs.
    //! Called INSIDE the recording session, after the NPV loop and before
    //! stopRecording().
    void recordCashflowsForTrades(
        const QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>& kernel,
        OREPortfolioParser& parser,
        const QuantLib::ext::shared_ptr<ore::data::Market>& pricingMarket);

    //! Force the lazy TodaysMarket to bootstrap OUTSIDE any recording session.
    /*! Idempotent and cheap after the first call. Touching one discount factor
        per configured discount curve is enough to trigger each curve's build;
        anything still lazy afterwards would build on a trade's tape, which
        ThinDiscountCurve refuses rather than silently records. */
    void warmMarketForThinRecording();
    bool marketWarmed_ = false;

    //! Built ONCE and reused across records. Rebuilding an EngineFactory per
    //! trade was measured to dominate thin-path recording; the market and the
    //! factory do not depend on the trade, only the marked values do, and those
    //! are cleared per tape via ThinRecordingMarket::clearTapeState().
    QuantLib::ext::shared_ptr<ThinRecordingMarket> thinMarket_;
    QuantLib::ext::shared_ptr<ore::data::EngineFactory> thinEngineFactory_;

    //! Curves the last analysed portfolio referenced, as (KeyType -> names).
    //! Only meaningful when haveUsedRiskFactors_; empty-and-false means "mark
    //! everything", which is the safe direction.
    std::map<ore::analytics::RiskFactorKey::KeyType, std::set<std::string>> usedRiskFactors_;
    bool haveUsedRiskFactors_ = false;

    //! Is this SimMarket quote one the portfolio actually reads?
    /*! Curve granularity: RiskFactorKey is (keytype, name, index), and the
        analyser reports (keytype -> names), so every pillar of a referenced
        curve matches and no pillar of an unreferenced one does. */
    bool riskFactorIsUsed(const ore::analytics::RiskFactorKey& k) const {
        auto it = usedRiskFactors_.find(k.keytype);
        return it != usedRiskFactors_.end() && it->second.count(k.name) > 0;
    }

    //! Rows captured in the last record() call
    size_t lastCashflowCount_ = 0;
    //! Trades whose cashflow extraction threw during the last recording.
    //! Non-zero means the report is missing rows for trades that DID price,
    //! so sum(PV base) will not equal the NPV.
    size_t lastCashflowFailures_ = 0;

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
