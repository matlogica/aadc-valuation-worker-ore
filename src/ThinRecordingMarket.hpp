/*
 * ThinRecordingMarket — a market used ONLY for recording trade kernels.
 *
 * THE IDEA
 * The discount factor is the interface between the user's market and the trade
 * kernels. The real market is built ONCE, outside any recording session, and
 * stays passive. When a trade asks for DF(ccy, d) during recording, this market
 * evaluates it against the real curve OFF TAPE and marks that single scalar as
 * the kernel's input. Nothing else is recorded: no bootstrap, no interpolation,
 * no curve object.
 *
 * So a kernel's inputs are exactly the DFs its trade touched, and sensitivities
 * come out w.r.t. those DFs. Mapping DF sensitivities back to market quotes is a
 * separate dDF/dQuote Jacobian applied downstream — deliberately NOT on the
 * trade tape.
 *
 * WHY NOT THE EXISTING DF HOOK
 * YieldTermStructure::discount(const Date&) marks discount factors too, but it
 * marks the result AFTER evaluating the curve, so the log-linear interpolation
 * runs on tape and every pillar it touches is marked as well. Measured on one
 * FX forward: 35 marked inputs, of which 28 were curve pillars and only ~6 were
 * at the trade's own dates. This class marks ~5.
 *
 * TWO THINGS THAT MUST HOLD
 *  1. The wrapped market is PASSIVE. It must have been built outside recording.
 *     If it is live on the tape, reading its value off-tape would silently sever
 *     the chain, so isRandom() is checked and a live curve is reported, not
 *     quietly accepted.
 *  2. The registry task must NOT be AADCTaskIncrementalPricing while this market
 *     is in use. That task arms the discount(Date) hook, which would re-mark the
 *     value this class already marked — and marking an already-marked value
 *     SPLITS it onto a fresh slot, orphaning the chain (see OREKernelRecorder).
 */

#pragma once

#include "AADCMarket.hpp"

#include <ql/AADCTask.hpp>
#include <ql/quotes/simplequote.hpp>
#include <ql/termstructures/yieldtermstructure.hpp>

#include <map>
#include <memory>
#include <string>

namespace ore {
namespace analytics {

using namespace ore::data;
using namespace QuantLib;

//! True when `x` carries tape connectivity. A passive value is safe to read.
inline bool aadcIsLive(const Real& x) {
#ifdef AADC_QL
    return idouble::isRecording() && x.isRandom();
#else
    (void)x;
    return false;
#endif
}

// ═══════════════════════════════════════════════════════════════════════════
// ThinDiscountCurve — DF(t) from the real curve, marked as ONE kernel input
// ═══════════════════════════════════════════════════════════════════════════

class ThinDiscountCurve : public YieldTermStructure {
public:
    ThinDiscountCurve(const Handle<YieldTermStructure>& real, std::string curveId)
        : YieldTermStructure(real->dayCounter()), real_(real),
          curveId_(std::move(curveId)) {}

    //! Forget every marked DF. Call between tapes: the cached idoubles belong
    //! to the tape that marked them, and handing one to a NEW recording would
    //! reference a slot on a dead tape.
    void clearTapeState() const { cache_.clear(); }

    Date maxDate() const override { return real_->maxDate(); }
    const Date& referenceDate() const override { return real_->referenceDate(); }
    Calendar calendar() const override { return real_->calendar(); }
    Natural settlementDays() const override { return real_->settlementDays(); }

protected:
    DiscountFactor discountImpl(Time t) const override {
        auto it = cache_.find(t);
        if (it != cache_.end()) return it->second;

        // OFF-TAPE evaluation. The Time overload deliberately: the Date
        // overload carries the input-marking hook, which is what puts the
        // interpolation and its pillars on the tape.
        Real dfReal = real_->discount(t, true);

        if (aadcIsLive(dfReal)) {
            // The wrapped market is on the tape. Reading .val here would cut
            // the chain and produce a kernel whose DF input is disconnected
            // from whatever it actually depends on — silently wrong risk.
            QL_FAIL("ThinDiscountCurve: underlying curve '"
                    << curveId_
                    << "' is LIVE on the tape. The recording market must wrap a "
                       "market built OUTSIDE the recording session.");
        }

        const double dfPassive = dfReal.val;
#ifdef AADC_QL
        // `t` is Real (=idouble) but is pure METADATA here: it is the dedup key
        // and the DF->zero-rate conversion factor, never a taped operand. The
        // stock discount(Date) hook takes .val for the same reason.
        const double tPassive = AAD_PASSIVE_SAFE(t);
        idouble df(dfPassive);
        df = aadcRegisterMarketInput(df, curveId_ + "/" + std::to_string(tPassive),
                                     AADCInputDiscountFactor, tPassive);
        cache_[t] = df;
#else
        cache_[t] = dfPassive;
#endif
        return cache_[t];
    }

private:
    Handle<YieldTermStructure> real_;
    std::string curveId_;
    mutable std::map<Time, DiscountFactor> cache_;
};

// ═══════════════════════════════════════════════════════════════════════════
// ThinMarkedQuote — an FX spot marked once, on first read
// ═══════════════════════════════════════════════════════════════════════════

class ThinMarkedQuote : public Quote, public Observer {
public:
    ThinMarkedQuote(Handle<Quote> real, std::string key)
        : real_(std::move(real)), key_(std::move(key)) {}

    bool isValid() const override { return !real_.empty() && real_->isValid(); }

    Real value() const override {
        if (marked_) return value_;
        Real v = real_->value();
        QL_REQUIRE(!aadcIsLive(v),
                   "ThinMarkedQuote: quote '" << key_ << "' is LIVE on the tape; "
                   "the recording market must wrap a passive market.");
#ifdef AADC_QL
        idouble q(v.val);
        value_ = aadcRegisterMarketInput(q, key_, AADCInputQuote, 0.0);
#else
        value_ = v;
#endif
        marked_ = true;
        return value_;
    }

    void clearTapeState() const { marked_ = false; }

    void update() override {}

private:
    Handle<Quote> real_;
    std::string key_;
    mutable bool marked_ = false;
    mutable Real value_ = 0.0;
};

// ═══════════════════════════════════════════════════════════════════════════
// ThinRecordingMarket — the decorator
// ═══════════════════════════════════════════════════════════════════════════

class ThinRecordingMarket : public AADCMarket {
public:
    explicit ThinRecordingMarket(const QuantLib::ext::shared_ptr<Market>& inner)
        : AADCMarket(inner), inner_(inner) {}

    Handle<YieldTermStructure>
    discountCurveImpl(const std::string& ccy,
                      const std::string& configuration = Market::defaultConfiguration) const override {
        return thinCurve(inner_->discountCurveImpl(ccy, configuration),
                         "Discount/" + ccy, configuration);
    }

    Handle<YieldTermStructure>
    yieldCurve(const std::string& name,
               const std::string& configuration = Market::defaultConfiguration) const override {
        return thinCurve(inner_->yieldCurve(name, configuration),
                         "Yield/" + name, configuration);
    }

    Handle<YieldTermStructure>
    yieldCurve(const YieldCurveType& type, const std::string& name,
               const std::string& configuration = Market::defaultConfiguration) const override {
        return thinCurve(inner_->yieldCurve(type, name, configuration),
                         yieldCurveTypeName(type) + "/" + name, configuration);
    }

    Handle<Quote>
    fxRateImpl(const std::string& ccypair,
               const std::string& configuration = Market::defaultConfiguration) const override {
        return thinQuote(inner_->fxRateImpl(ccypair, configuration),
                         "FX/" + ccypair, configuration);
    }

    Handle<Quote>
    fxSpotImpl(const std::string& ccypair,
               const std::string& configuration = Market::defaultConfiguration) const override {
        return thinQuote(inner_->fxSpotImpl(ccypair, configuration),
                         "FXSpot/" + ccypair, configuration);
    }

    //! Between tapes: drop marked values but KEEP the wrapper objects, so the
    //! EngineFactory and any engines holding these handles stay valid and are
    //! not rebuilt per trade.
    void clearTapeState() const {
        for (const auto& [id, h] : curves_)
            if (auto c = QuantLib::ext::dynamic_pointer_cast<ThinDiscountCurve>(
                    h.currentLink()))
                c->clearTapeState();
        for (const auto& [k, h] : quotes_)
            if (auto q = QuantLib::ext::dynamic_pointer_cast<ThinMarkedQuote>(
                    h.currentLink()))
                q->clearTapeState();
    }

private:
    //! One thin wrapper per curve id, so repeated lookups share the DF cache
    //! (and therefore the marked inputs) instead of re-marking per call.
    //! CONFIGURATION IS PART OF THE KEY.
    /*! Market::discountCurve(ccy, configuration) dispatches to
        discountCurveImpl(ccy, configuration), and the EngineFactory is built
        with config_->marketConfigurations(), which selects different
        configurations for MarketContext::pricing / irCalibration /
        fxCalibration. Keyed on the id alone, whichever configuration asked
        FIRST won the cache slot and every later request for another
        configuration silently received the wrong curve's discount factors --
        a wrong NPV, not merely wrong risk. The marked input name derives from
        the same id, so it collided identically. Not reachable in the shipped
        fixtures, which define a single configuration. */
    Handle<YieldTermStructure> thinCurve(const Handle<YieldTermStructure>& real,
                                         const std::string& id,
                                         const std::string& configuration) const {
        if (real.empty()) return real;
        const std::string key = configuration + "|" + id;
        auto it = curves_.find(key);
        if (it != curves_.end()) return it->second;
        Handle<YieldTermStructure> h(
            QuantLib::ext::make_shared<ThinDiscountCurve>(real, key));
        curves_[key] = h;
        return h;
    }

    Handle<Quote> thinQuote(const Handle<Quote>& real, const std::string& id,
                            const std::string& configuration) const {
        if (real.empty()) return real;
        const std::string key = configuration + "|" + id;
        auto it = quotes_.find(key);
        if (it != quotes_.end()) return it->second;
        Handle<Quote> h(QuantLib::ext::make_shared<ThinMarkedQuote>(real, key));
        quotes_[key] = h;
        return h;
    }

    QuantLib::ext::shared_ptr<Market> inner_;
    mutable std::map<std::string, Handle<YieldTermStructure>> curves_;
    mutable std::map<std::string, Handle<Quote>> quotes_;
};

}  // namespace analytics
}  // namespace ore
