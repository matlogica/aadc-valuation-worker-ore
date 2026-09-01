/*
 * AADC Live Risk ORE Kernel Recorder - Implementation
 */

#include "OREKernelRecorder.hpp"
#include "OREConfig.hpp"
#include "AADCMarket.hpp"
#include "ThinRecordingMarket.hpp"
#include <AADCPricingWorkerT.hpp>
#include <chrono>

#include <aadc/computeblocks/KernelRunner.hpp>

#include <ql/errors.hpp>
#include <orea/app/portfolioanalyser.hpp>
#include <aadcNG/ComputeBlocks.h>
#include <set>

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

void OREKernelRecorder::warmMarketForThinRecording() {
    if (marketWarmed_) return;

    QL_REQUIRE(!idouble::isRecording(),
               "warmMarketForThinRecording: must run OUTSIDE a recording session");

    auto mkt = config_->market();
    QL_REQUIRE(mkt, "warmMarketForThinRecording: no market built");

    // Touch one discount factor per configured discount curve. TodaysMarket is
    // lazy, so this is what actually runs each bootstrap; doing it here means it
    // happens ONCE, off tape, instead of on the first trade's tape.
    auto tmp = config_->todaysMarketParams();
    size_t warmed = 0, failed = 0;
    if (tmp) {
        for (const auto& config : {std::string(Market::defaultConfiguration)}) {
            for (const auto& [ccy, _] :
                 tmp->mapping(ore::data::MarketObject::DiscountCurve, config)) {
                try {
                    auto h = mkt->discountCurve(ccy);
                    if (!h.empty()) { (void)h->discount(1.0, true); ++warmed; }
                } catch (const std::exception&) {
                    // A curve that cannot build is not fatal here: no trade that
                    // needs it could have priced anyway, and ThinDiscountCurve
                    // still refuses to record a live one.
                    ++failed;
                }
            }
        }
    }
    // Set only once the work is DONE. Set on entry, a throw from the
    // QL_REQUIREs above (recording already active, or no market built)
    // propagated out of record() and left the flag true, so the next record()
    // skipped warming entirely and let lazy curves bootstrap onto a trade's
    // tape -- exactly what this function exists to prevent.
    marketWarmed_ = true;

    if (options_.verbose)
        std::cout << options_.context << ": warmed " << warmed
                  << " discount curves off-tape (" << failed << " unavailable)"
                  << std::endl;
}

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
OREKernelRecorder::record(OREPortfolioParser& parser) {
    QL_REQUIRE(parser.hasParsedPortfolio(), "OREKernelRecorder::record: no portfolio parsed");

    // Reset market for fresh lazy build inside recording.
    // This creates a new TodaysMarket (cheap in lazy mode) so that curve/vol
    // construction happens during recording, allowing AADCLoader to mark quotes.

    if (options_.useThinMarket) {
        // NO per-record reset. The whole point is that the market is built once
        // and reused, so nothing curve-shaped is rebuilt per trade.
        //
        // TodaysMarket is LAZY, so it must be forced to build BEFORE recording
        // starts — otherwise the first trade's DF request would bootstrap the
        // curve live on its tape, which ThinDiscountCurve rejects by design.
        warmMarketForThinRecording();
    } else {
        config_->resetMarketForRecording();
    }

    // ── Which risk factors does this portfolio actually touch? ───────────
    // MUST happen BEFORE startRecording(). PortfolioAnalyser builds the
    // portfolio against a DependencyMarket, and QuantLib Real is idouble — a
    // build inside the recording session would tape every operation of that
    // throwaway pricing run onto the kernel.
    //
    // The copy is not optional either: Portfolio::build() installs instruments
    // on the trades, so handing the analyser the parser's own portfolio would
    // leave it built against the FAKE market. Round-trip through XML to get an
    // independent instance.
    usedRiskFactors_.clear();
    haveUsedRiskFactors_ = false;
    if (options_.filterUnusedMarketInputs && options_.useSimMarket) {
        try {
            auto pfCopy = QuantLib::ext::make_shared<ore::data::Portfolio>();
            pfCopy->fromXMLString(parser.portfolio()->toXMLString());

            auto fallbackConfig = config_->iborFallbackConfig()
                ? config_->iborFallbackConfig()
                : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig());

            ore::analytics::PortfolioAnalyser pa(
                pfCopy, config_->pricingEngineData(), config_->baseCurrency(),
                config_->curveConfigs(), config_->refDataManager(), fallbackConfig);

            usedRiskFactors_ = pa.riskFactors();
            haveUsedRiskFactors_ = true;

            if (options_.verbose) {
                size_t nCurves = 0;
                for (const auto& [kt, names] : usedRiskFactors_) nCurves += names.size();
                std::cout << options_.context << ": PortfolioAnalyser found "
                          << nCurves << " referenced curves across "
                          << usedRiskFactors_.size() << " risk factor types"
                          << std::endl;
            }
        } catch (const std::exception& e) {
            // FAIL OPEN. A tape that marks too much is merely slow; a tape that
            // marks too little reports a silent zero sensitivity.
            std::cout << options_.context
                      << ": PortfolioAnalyser failed (" << e.what()
                      << ") — marking the full SimMarket universe" << std::endl;
            usedRiskFactors_.clear();
            haveUsedRiskFactors_ = false;
        }
    }

    auto res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();

    // NG port: 1.x's AADC_UseCompressedCode has no aadc-ng equivalent — NG
    // uses its own VLE tape encoding with no separate compressed-code mode.

    res->aadc_func->startRecording();
    AADCDebugStart();

    auto& registry = AADCKernelInputOutputRegistryInstance();
    registry.reset();
    // NG PORT — ROOT-CAUSE FIX. The task must be chosen UP FRONT, before any
    // market/curve construction, because it selects WHICH mechanism supplies
    // the kernel's market inputs. Switching it mid-flow leaves the reference
    // curves half-built under the other regime and corrupts the recorded NPV
    // (measured: base NPV 113190.756509 -> 17256.62848873).
    //
    //  * SimMarket path: the inputs are the SimMarket spread quotes marked
    //    below, so the DF re-marking hook in
    //    YieldTermStructure::discount(const Date&) must be OFF. That hook fires
    //    only under AADCTaskIncrementalPricing, and it calls
    //    aadcRegisterMarketInput() on a discount factor that is ALREADY a live
    //    tape value descending from those spread quotes. Under aadc-ng the
    //    registration does push_back (which ALIASES the DF's slot) then
    //    markAsInput(), and marking an aliased value SPLITS it onto a fresh
    //    slot, ORPHANING the original chain. The engine then consumes an
    //    independent leaf "Discount/<ccy>/<dateSerial>" and the trade NPV loses
    //    all dependence on the spread quotes — every discount-curve sensitivity
    //    comes back zero. AADC 1.x tolerated this because a 1.x idouble carries
    //    its tape index inside the object, so re-marking does not orphan
    //    upstream. This is a genuine 1.x -> aadc-ng semantic difference.
    //
    //  * Non-SimMarket path: that same hook IS the input-marking mechanism;
    //    disabling it there yields zero market inputs.
    //
    // Measured on testdata/fx (SimMarket path): the 4 SimMarket DiscountCurve
    // rows appear and match native ORE's bump-and-revalue deltas to
    // 0.004%-0.082%, and the FX delta is corrected from -1131.91 to +8467.58
    // (ORE FD 8383.05 with gamma -169.35 => delta + gamma/2 = 8382.90, 0.002%).
    // Thin-market recording uses T0Pricing for the same reason SimMarket does:
    // it must keep the discount(Date) hook OFF. ThinDiscountCurve marks the DF
    // itself, and the hook would re-mark an already-marked value — which SPLITS
    // it onto a fresh slot and orphans the chain (see the note above).
    registry.task = (options_.useSimMarket || options_.useThinMarket)
                        ? AADCTaskT0Pricing
                        : AADCTaskIncrementalPricing;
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
                options_.continueOnError,
                /*useSpreadedTermStructures=*/true,
                /*cacheSimData=*/false,
                /*allowPartialScenarios=*/false,
                fallbackConfig);

            auto t1 = std::chrono::steady_clock::now();
            if (options_.verbose)
                std::cout << options_.context << ": SimMarket built in "
                          << std::chrono::duration<double>(t1-t0).count() << "s" << std::endl;

            // Print marks cost real time; arm them only when FD_CHECK uses them.
            const bool fd_check_enabled = std::getenv("AADC_FD_CHECK") != nullptr;

            // Mark all SimMarket spread quotes as AADC inputs.
            // Reserve print-name storage up front: markAsPrint keeps the char*
            // we hand it, so the strings must never be reallocated afterwards.
            res->print_input_names.reserve(simMarket->simData().size() + 8);
            res->print_input_varidx.reserve(simMarket->simData().size() + 8);
            size_t nSimInputs = 0;
            size_t nSkippedInputs = 0;

            for (const auto& [rfKey, quote] : simMarket->simData()) {
                // Leave a quote no trade on this tape references as a passive
                // double: the spreaded curve above it then constant-folds, and
                // the sensitivity that disappears was structurally zero.
                if (haveUsedRiskFactors_ && !riskFactorIsUsed(rfKey)) {
                    ++nSkippedInputs;
                    continue;
                }
                std::ostringstream oss;
                oss << rfKey;
                std::string name = oss.str();

                Real val = quote->value();
                val = aadcRegisterMarketInput(val, name, AADCInputQuote, 0.0);
                // A1a: markAsPrint so the FD_CHECK harness can bump this slot
                // as an intermediate. GATED — print marks are not free: each one
                // emits a [fwd]/[adj] event on EVERY replay (GBs of stdout on a
                // large book) and forces the interpreter, since aadc-ng will not
                // dispatch a compiled forward kernel over a marked segment
                // (apiNG.h: "print marks forcing the interpreter"). Only the
                // FD_CHECK diagnostic needs them, so only it pays for them.
                if (fd_check_enabled) {
                    res->print_input_names.push_back(name);
                    res->print_input_varidx.push_back(
                        val.markAsPrint(res->print_input_names.back().c_str()));
                }
                quote->setValue(val);
                nSimInputs++;
            }
            auto t2 = std::chrono::steady_clock::now();
            if (options_.verbose)
                std::cout << options_.context << ": Marked " << nSimInputs
                          << " SimMarket spread quotes as AADC inputs"
                          << (nSkippedInputs ? " (skipped " + std::to_string(nSkippedInputs)
                                                 + " unreferenced)" : "")
                          << " (" << std::chrono::duration<double>(t2-t1).count()
                          << "s)" << std::endl;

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
        } else if (options_.useThinMarket) {
            // THIN path. The market was built once, outside recording, and is
            // passive; ThinRecordingMarket turns each DF request into exactly
            // one marked input and records no curve at all.
            //
            // The market and the EngineFactory are built ONCE and reused: they
            // do not depend on the trade, and rebuilding the factory per trade
            // was the dominant remaining cost. Only the MARKED VALUES are
            // per-tape, and those are dropped here.
            if (!thinEngineFactory_) {
                auto fallbackConfig = config_->iborFallbackConfig()
                    ? config_->iborFallbackConfig()
                    : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig());

                thinMarket_ = QuantLib::ext::make_shared<ThinRecordingMarket>(config_->market());
                thinEngineFactory_ = QuantLib::ext::make_shared<EngineFactory>(
                    config_->pricingEngineData(), thinMarket_,
                    config_->marketConfigurations(), config_->refDataManager(),
                    fallbackConfig);
            }
            // A cached idouble belongs to the tape that marked it; carrying one
            // into a new recording would reference a slot on a dead tape.
            thinMarket_->clearTapeState();

            parser.buildWithFactory(thinEngineFactory_, options_.context);
            pricingMarket = thinMarket_;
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
                // NG port: 1.x's CAAD_iVarIsRandom(&x.val) took the address of the
                // payload; aadc-ng asks the same question through the handle-aware
                // member idoubleNG::isRandom().
                bool npvIsRandom = npv.isRandom();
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

        // ── Cashflow report ────────────────────────────────────────────────
        // MUST run inside the recording session: markAsOutput() is only legal
        // while isRecording() is true. That is why enabling this is a
        // RECORD-TIME decision - flow outputs cannot be added to an existing
        // kernel, only re-recorded.
        if (options_.recordCashflows) {
            recordCashflowsForTrades(res, parser, pricingMarket);
        }

    } catch (std::exception& e) {
        std::cout << options_.context << " error: " << e.what() << std::endl;
        AADCDebugStop();
        res->aadc_func->stopRecording();
        return nullptr;
    }

    AADCDebugStop();
    res->aadc_func->stopRecording();

    // DIAGNOSTIC (AADC_COMPILE=1): aadc-ng does NOT auto-compile at
    // stopRecording(); with no compile() call the tape replays through the
    // INTERPRETER. This opt-in installs per-segment kernels so the codegen
    // path can be exercised and compared.
    if (std::getenv("AADC_COMPILE")) {
        auto cr = res->aadc_func->compile();
        std::cerr << "[COMPILE] forward kernels=" << cr.forward_kernels
                  << " reverse kernels=" << cr.reverse_kernels << std::endl;
    }

    // Print block tree for diagnostics
    if (options_.verbose) {
        // NG port: aadc-ng issue #332/#411 made the ComputeBlock tree
        // TAPE-OWNED and reachable only through opaque block ids — there is no
        // `getTopBlock()` returning a shared_ptr tree to walk, and no
        // `aadc::printBlocks`. `aadcNG::blocks(f)` is the depth-first
        // pre-order range over it; the node view is lazy, so the name lookup
        // is the only C call this walk pays for.
        std::cout << options_.context << ": Block tree:" << std::endl;
        auto th_dbg = res->aadc_func->tapeHandle();
        std::cout << "  tape numVars=" << CAADNG_Ctl_TapeNumVars(th_dbg)
                  << "  rootBlock=" << res->aadc_func->rootBlock() << std::endl;
        for (const auto& b : aadcNG::blocks(*res->aadc_func)) {
            const char* nm = b.name();
            uint64_t sb = 0, se = 0;
            const bool ok = CAADNG_Ctl_CBNodeRange(th_dbg, b.id(), &sb, &se) != 0;
            std::cout << "  block id=" << b.id() << " '" << (nm ? nm : "(unnamed)")
                      << "' range=" << (ok ? "[" + std::to_string(sb) + "," + std::to_string(se) + ")"
                                           : "(no range)")
                      << std::endl;
        }
    }

    // Collect statistics
    res->num_active_to_passive = res->aadc_func->getPassiveWarnings().size();

    std::stringstream ss;
    res->aadc_func->printPassiveExtractLocations(ss, options_.context.c_str());
    res->active_to_passive_locs = ss.str();
    if (options_.verbose) {
        std::cout << res->active_to_passive_locs << std::endl;
    }
    // NG port: 1.x's outOpStats() / outStats() tape-statistics dumps have no
    // aadc-ng equivalent (NG's introspection surface is the block tree plus
    // the passive-warning list, both used above). The fields stay in the
    // kernel struct — downstream code prints them — so clear them rather than
    // leave them uninitialised.
    res->ops_stats.clear();
    res->rec_stats.clear();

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
    // NG port: aadc-ng issue #332 removed KernelRunner — the canonical replay
    // drive is aadc_func->forward(ws) / ->reverse(ws), which walks the
    // tape-owned ComputeBlock tree itself, and the per-segment solver state the
    // runner used to cache now lives on the WORKSPACE. 1.x's top_context
    // (avx_use, use_prev_solution) has no NG equivalent: NG replay is scalar by
    // design, and SPECIALIZED solver blocks (Newton, Brent, LM) handle
    // warm-start internally.

    return res;
}

// ═══════════════════════════════════════════════════════════════════════════
// Internal Implementation
// ═══════════════════════════════════════════════════════════════════════════
// Cashflow report
// ═══════════════════════════════════════════════════════════════════════════

void OREKernelRecorder::recordCashflowsForTrades(
    const QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>& kernel,
    OREPortfolioParser& parser,
    const QuantLib::ext::shared_ptr<ore::data::Market>& pricingMarket) {

    using RC = AADCT0LiveRiskKernel::RecordedCashflow;

    lastCashflowCount_ = 0;
    const std::string baseCcy = config_->baseCurrency();
    const std::string configuration = Market::defaultConfiguration;

    size_t nMarked = 0, nPassive = 0, nTruncated = 0, nFailed = 0;

    // Mark one differentiable amount, or - when it is a record-time constant -
    // store the constant and burn no output slot.
    //
    // markAsOutput() on a fully-passive fp value yields a bank-0 c-ref rather
    // than a workspace slot, so marking it would cost an output for a number we
    // already know. On a fixed-leg book `amount` is passive for every flow.
    auto markField = [&](RC& m, size_t f, QuantLib::Real v, uint8_t bit,
                         const std::string& key) {
        m.recordingValue[f] = v.val;                 // always keep the record-time value
        if ((options_.cashflowFields & bit) == 0) return;
        if (!v.isRandom()) { ++nPassive; return; }   // outputIndex stays -1
        m.outputIndex[f] = static_cast<int32_t>(kernel->cashflow_outputs.size());
        kernel->cashflow_outputs.push_back({key, v.markAsOutput()});
        ++nMarked;
    };

    for (const auto& [tradeId, trade] : parser.trades()) {
        if (!trade) continue;
        try {
            // NOTE: this is the same call ReportWriter::writeCashflow makes, so
            // the row set and every field is ORE's own - we add no columns.
            auto rows = trade->cashflows(baseCcy, pricingMarket, configuration,
                                         options_.includePastCashflows);

            const std::string tradeType = trade->tradeType();
            size_t n = 0;
            for (const auto& d : rows) {
                if (options_.maxCashflowsPerTrade != 0 && n >= options_.maxCashflowsPerTrade) {
                    nTruncated += rows.size() - n;
                    break;
                }
                ++n;

                RC m;
                m.tradeId      = tradeId;
                m.tradeType    = tradeType;
                m.flowType     = d.flowType;
                m.currency     = d.currency;
                m.baseCurrency = d.baseCurrency.empty() ? baseCcy : d.baseCurrency;
                m.legOrdinal   = static_cast<int32_t>(d.legNo);
                m.legLabel     = std::to_string(d.legNo);
                m.sequenceNo   = static_cast<int32_t>(d.cashflowNo);
                m.payDateSerial      = static_cast<int32_t>(d.payDate.serialNumber());
                m.accrualStartSerial = static_cast<int32_t>(d.accrualStartDate.serialNumber());
                m.accrualEndSerial   = static_cast<int32_t>(d.accrualEndDate.serialNumber());
                m.fixingDateSerial   = static_cast<int32_t>(d.fixingDate.serialNumber());

                // Metadata, never read from the workspace. discountFactor and
                // fxRateLocalBase are MARKET INPUTS, not derived outputs - they
                // are already registered on the input side, so double-marking
                // them here would be wrong as well as wasteful.
                m.recordingDiscountFactor  = d.discountFactor.val;
                m.recordingFxRateLocalBase = d.fxRateLocalBase.val;
                m.recordingNotional        = d.notional.val;
                m.recordingCoupon          = d.coupon.val;
                m.recordingAccrual         = d.accrual.val;

                // Which optional fields this row actually carries. A presence
                // bit, not a sentinel: ORE writes Null<Real>() into fields a
                // product does not have, and that must not read as a real 0.
                m.present = aadc_liverisk::HasAmount | aadc_liverisk::HasPresentValue |
                            aadc_liverisk::HasPvBase | aadc_liverisk::HasDiscountFactor |
                            aadc_liverisk::HasFxRate | aadc_liverisk::HasNotional |
                            aadc_liverisk::HasAccrualDates;
                if (d.fixingDate != QuantLib::Date())
                    m.present |= aadc_liverisk::HasFixingDate;
                if (d.coupon != QuantLib::Null<QuantLib::Real>())
                    m.present |= aadc_liverisk::HasCoupon;
                if (d.accrual != QuantLib::Null<QuantLib::Real>())
                    m.present |= aadc_liverisk::HasAccrual;

                // Backend-specific columns the common core does not model.
                // Interned by the registry; ORE's cap/floor surface lives here
                // rather than forcing a struct change on every other backend.
                if (d.floorStrike != QuantLib::Null<QuantLib::Real>())
                    m.extras.emplace_back("FloorStrike", std::to_string(d.floorStrike.val));
                if (d.capStrike != QuantLib::Null<QuantLib::Real>())
                    m.extras.emplace_back("CapStrike", std::to_string(d.capStrike.val));

                const std::string keyBase = tradeId + "|" + std::to_string(m.legOrdinal) + "|" +
                                            std::to_string(m.sequenceNo) + "|";
                markField(m, 0, d.amount,           aadc_liverisk::FlowFieldAmount,           keyBase + "A");
                markField(m, 1, d.presentValue,     aadc_liverisk::FlowFieldPresentValue,     keyBase + "PV");
                markField(m, 2, d.presentValueBase, aadc_liverisk::FlowFieldPresentValueBase, keyBase + "PVB");

                kernel->cashflow_meta.push_back(std::move(m));
            }
        } catch (const std::exception& e) {
            // Per-trade isolation, mirroring ORE's own cashflow writer: one
            // product that cannot produce a cashflow report must not abort the
            // whole recording.
            ++nFailed;
            if (options_.verbose) {
                std::cout << "  Cashflows(" << tradeId << "): ERROR (" << e.what() << ")"
                          << std::endl;
            }
        }
    }

    // Does this report's flow set correspond to what the NPV contains?
    //
    // ORE's NPV EXCLUDES flows that have already paid, so including past flows
    // makes the report more complete AND less reconcilable. Measured on
    // testdata/fx, which holds a matured forward (NPV 0, one past flow worth
    // 28,557.75):
    //
    //     includePastCashflows=false -> 2 rows, sum == NPV to 4e-11
    //     includePastCashflows=true  -> 4 rows, sum off by 2.9e+04
    //
    // So the past-flow term is INVERTED relative to the mock backend, whose
    // pricer sums every coupon from the start date and therefore needs them in.
    //
    // A per-trade cap drops rows the NPV still contains, and a trade whose
    // cashflows() throws still PRICED -- its NPV is in the total while it
    // contributes no rows. Both break the correspondence in the other direction.
    // The field mask belongs here too, and must cover EVERY summed field, not
    // just the PV base. markField() early-returns for any cleared bit, leaving
    // no output slot, so readFlowValue() falls back to the recording value and
    // that column freezes while the NPV moves. Masking PVB alone still left
    // Amount and PresentValue frozen under a "clean" flag.
    kernel->cashflows_reconcile =
        !options_.includePastCashflows && options_.maxCashflowsPerTrade == 0 &&
        nFailed == 0 &&
        (options_.cashflowFields & aadc_liverisk::FlowFieldsDefault) ==
            aadc_liverisk::FlowFieldsDefault;
    lastCashflowFailures_ = nFailed;
    lastCashflowCount_ = kernel->cashflow_meta.size();

    std::cout << options_.context << ": cashflow rows=" << lastCashflowCount_
              << " outputs marked=" << nMarked
              << " passive (constant at record time)=" << nPassive;
    if (nTruncated) std::cout << " TRUNCATED=" << nTruncated;
    if (nFailed)    std::cout << " trades failed=" << nFailed;
    std::cout << std::endl;
}

// ═══════════════════════════════════════════════════════════════════════════

QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
OREKernelRecorder::recordImpl(
    const std::map<std::string, QuantLib::ext::shared_ptr<ore::data::Trade>>& trades) {

    auto res = QuantLib::ext::make_shared<AADCT0LiveRiskKernel>();
    res->aadc_func = QuantLib::ext::make_shared<aadc::AADCFunctions<__m256d>>();

    // NG port: 1.x's AADC_UseCompressedCode has no aadc-ng equivalent — NG
    // uses its own VLE tape encoding with no separate compressed-code mode.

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
                // NG port: 1.x's CAAD_iVarIsRandom(&x.val) took the address of the
                // payload; aadc-ng asks the same question through the handle-aware
                // member idoubleNG::isRandom().
                bool npvIsRandom = npv.isRandom();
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
    // NG port: 1.x's outOpStats() / outStats() tape-statistics dumps have no
    // aadc-ng equivalent (NG's introspection surface is the block tree plus
    // the passive-warning list, both used above). The fields stay in the
    // kernel struct — downstream code prints them — so clear them rather than
    // leave them uninitialised.
    res->ops_stats.clear();
    res->rec_stats.clear();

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
    // NG port: aadc-ng issue #332 removed KernelRunner — the canonical replay
    // drive is aadc_func->forward(ws) / ->reverse(ws), which walks the
    // tape-owned ComputeBlock tree itself, and the per-segment solver state the
    // runner used to cache now lives on the WORKSPACE. 1.x's top_context
    // (avx_use, use_prev_solution) has no NG equivalent: NG replay is scalar by
    // design, and SPECIALIZED solver blocks (Newton, Brent, LM) handle
    // warm-start internally.

    return res;
}

} // namespace ore::analytics
