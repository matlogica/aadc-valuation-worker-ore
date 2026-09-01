#pragma once
#include <aadc/idouble.h>
#include <aadc/aadc.h>
#include <ql/AADCTask.hpp>
#include <AADCPricingWorkerT.hpp>

#include <ql/time/date.hpp>
#include <ql/shared_ptr.hpp>

#include <array>
#include <cstdint>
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

        // A1a: names of every markAsPrint-ed market input, and the FULL
        // flag-decorated varIdx of each, parallel arrays.
        //
        // The varIdx MUST be captured at mark time: CAADNG_Ctl_GetPrintMark
        // reports only the BANK-LOCAL true_idx (varIdx >> 4), dropping the
        // 4-bit bank code, while CAADNG_Ctl_ForwardWithIntermediateBump
        // addresses a slot by its full varIdx under the per-bank workspace.
        // markAsPrint() RETURNS exactly that value, so the mark site is the
        // only lossless place to record it.
        std::vector<std::string> print_input_names;
        std::vector<uint64_t> print_input_varidx;

        std::vector<std::pair<std::string, aadc::AADCResult>> trade_outputs;
        std::vector<double> trade_weights;

        // ── Cashflow report ────────────────────────────────────────────────
        //! One cashflow row captured at record time. Mirrors
        //! ore::data::TradeCashflowReportData; dates as QuantLib serials so the
        //! worker-side registry stays free of ql/.
        struct RecordedCashflow {
            std::string tradeId;       //!< kernel-side string id, as in trade_outputs[i].first
            std::string tradeType;     //!< ORE "Type"
            std::string flowType;      //!< ORE "FlowType"
            std::string currency;      //!< flow currency
            std::string baseCurrency;  //!< ORE "BaseCurrency"
            std::string legLabel;      //!< ORE's leg number as text
            int32_t legOrdinal = 0;    //!< stable 0-based leg index (drill-down sort key)
            int32_t sequenceNo = 0;    //!< ORE cashflowNo; matches ORE's own report
            int32_t payDateSerial = 0, accrualStartSerial = 0,
                    accrualEndSerial = 0, fixingDateSerial = 0;
            double recordingDiscountFactor = 0.0, recordingFxRateLocalBase = 1.0;
            double recordingNotional = 0.0, recordingCoupon = 0.0, recordingAccrual = 0.0;
            uint32_t present = 0;      //!< FlowFieldPresence bits
            std::vector<std::pair<std::string, std::string>> extras;
            //! -1 when the field was passive at record time; then recordingValue[f] holds it.
            std::array<int32_t, 3> outputIndex{{-1, -1, -1}};
            std::array<double,  3> recordingValue{{0.0, 0.0, 0.0}};
        };

        //! Marked flow amounts. Key: "<tradeId>|<legOrdinal>|<seq>|<field>".
        std::vector<std::pair<std::string, aadc::AADCResult>> cashflow_outputs;
        //! Passive per-flow metadata, one entry per report ROW (not parallel to
        //! cashflow_outputs - a row contributes 0..3 outputs via outputIndex).
        std::vector<RecordedCashflow> cashflow_meta;

        std::vector<std::string> curve_names;
        std::vector<QuantLib::Date> curve_grid;
        std::vector<std::vector<aadc::AADCResult>> curve_outputs;


        // NG port: aadc-ng issue #332 removed KernelRunner. The canonical
        // replay drive is `aadc_func->forward(ws)` / `->reverse(ws)`, which
        // walks the tape-owned ComputeBlock tree itself (so SPECIALIZED
        // segments still dispatch their strategy), and the per-block state the
        // runner used to hold now lives on the WORKSPACE. Nothing to store.
        //
        // The workspace is parameterised by a backend DESCRIPTOR, not an
        // element type: `aadc::AADCWorkSpace<__m256d>` is a compat alias for
        // `aadcNG::AADCWorkSpace<aadcNG::AADCScalarF64>` (see ql/types.hpp) —
        // aadc-ng replay is scalar, so the 1.x mmType argument is ignored.
        std::shared_ptr<aadc::AADCWorkSpace<__m256d>> ws;

        double kernel_time_sec;

        //! Set market input value by index (for template compatibility)
        void setInputValue(size_t index, double value);

        //! Run forward pass and return trade NPVs (for template compatibility)
        std::vector<double> runForward() const;

        //! Run reverse (adjoint) pass with output seeds (for template compatibility)
        void runReverse(const std::vector<double>& outputSeeds);

        //! Install compiled kernels on this (stopped) tape. Idempotent.
        /*! Called by AADCPricingWorkerT when a trade batch SEALS -- the kernel
            is immutable once recorded, so a full batch will never grow and is
            worth compiling.

            compile()'s own default is CAADNG_Backend_CScalarF64, which emits C
            and shells out to cc/as + dlopen per segment. Measured at 200
            kernels: 0.10s to install the JIT against 110s for the C backend,
            bitwise identical results either way (aadc-ng#745).

            But the scalar JIT ids must NOT be hardcoded (aadc-ng#659) -- they
            are arch-paired and the wrong one is not symmetric: 16 on aarch64
            installs ZERO segments silently. A negative `backend`, the default,
            asks hostScalarJitBackend() for the id native to the running host
            (x86-64+AVX2 -> BinX64ScalarF64, aarch64 -> BinArm64ScalarF64,
            anything else INCLUDING pre-AVX2 x86-64 -> CScalarF64). Every value
            it can return dispatches on the ScalarF64 workspace we already use. */
        aadc_liverisk::CompileStats compileKernel(int backend = -1);

        //! Are the workspace VALUES current for the inputs last written?
        /*! Cleared by setInputValue(), set by any forward drive. runReverse()
            consults it so a per-trade risk loop pays for ONE forward, not one
            per trade: between two seeds nothing writes a value, so the second
            forward recomputes bit-identical numbers.

            This is a VALUE-freshness flag only. It says nothing about adjoints
            — runReverse() still resetDiff()s every call, because the reverse
            walk ACCUMULATES into the input adjoint plane and trade i+1 would
            otherwise inherit trade i's sensitivities.

            `mutable` because runForward() is const: it mutates workspace state
            through a shared_ptr regardless, so the flag is no less const than
            the drive it tracks. */
        mutable bool values_current = false;

        //! Get sensitivity of outputs w.r.t. a market input (after runReverse)
        double getSensitivity(size_t inputIndex) const;

        //! What this backend can do (core/CashflowBackend.hpp contract).
        aadc_liverisk::CashflowCapabilities cashflowCapabilities() const;

        //! CashflowBackend requirement -- see CashflowBackend.hpp. Set once at
        //! stopRecording() from aadc_func->getPassiveWarnings().size(), so it is
        //! a record-time property and does not move on a tick.
        size_t passiveConversionCount() const {
            return num_active_to_passive < 0 ? 0u : static_cast<size_t>(num_active_to_passive);
        }

        const std::string& passiveConversionLocations() const { return active_to_passive_locs; }

        //! CashflowBackend requirement -- see the note there. ORE's NPV EXCLUDES
        //! flows that have already paid, so `sum(PV base) == NPV` holds only when
        //! past flows are EXCLUDED from the report. That is the opposite of the
        //! mock backend, whose pricer sums every coupon from the start date.
        bool cashflows_reconcile = true;
        bool cashflowsReconcileToNpv() const { return cashflows_reconcile; }

        //! THE PLUGIN SEAM. Value of one row's one field, from the CURRENT
        //! workspace. Flow amounts are marked OUTPUTS, so this reads the REPLAY
        //! -- a market tick refreshes flows with no re-pricing. Grouping, sign
        //! splitting, weights and accumulator layout live in the core, so this
        //! backend cannot disagree with them.
        double readFlowValue(size_t row, aadc_liverisk::FlowAmountField f) const;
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
