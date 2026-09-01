/*
 * AADCMarket - Market decorator that ensures curveId is set on all yield curves
 *
 * During AADC recording, YieldTermStructure::discount(Date) only registers
 * discount factors as AADC inputs when curveId_ is non-empty. TodaysMarket
 * sets curveId_ on top-level curves built by YieldCurve, but forwarding
 * term structures on IborIndex/SwapIndex objects may not have it set.
 *
 * AADCMarket wraps a Market instance and intercepts calls that return
 * yield curves or indices, ensuring curveId_ is populated.
 */

#pragma once

#include <ored/marketdata/market.hpp>

#include <ql/indexes/iborindex.hpp>
#include <ql/indexes/swapindex.hpp>
#include <ql/termstructures/yieldtermstructure.hpp>

namespace ore {
namespace analytics {

using namespace ore::data;
using namespace QuantLib;
using std::string;

class AADCMarket : public Market {
public:
    explicit AADCMarket(const QuantLib::ext::shared_ptr<Market>& inner)
        : Market(inner->handlePseudoCurrencies()), inner_(inner) {}

    Date asofDate() const override { return inner_->asofDate(); }

    // ═══════════════════════════════════════════════════════════════════
    // Yield curves — intercept to set curveId
    // ═══════════════════════════════════════════════════════════════════

    Handle<YieldTermStructure> yieldCurve(const YieldCurveType& type, const string& name,
                                          const string& configuration = Market::defaultConfiguration) const override {
        auto h = inner_->yieldCurve(type, name, configuration);
        ensureCurveId(h, yieldCurveTypeName(type) + "/" + name);
        return h;
    }

    Handle<YieldTermStructure> discountCurveImpl(const string& ccy,
                                                  const string& configuration = Market::defaultConfiguration) const override {
        auto h = inner_->discountCurveImpl(ccy, configuration);
        ensureCurveId(h, "Discount/" + ccy);
        return h;
    }

    Handle<YieldTermStructure> yieldCurve(const string& name,
                                          const string& configuration = Market::defaultConfiguration) const override {
        auto h = inner_->yieldCurve(name, configuration);
        ensureCurveId(h, "Yield/" + name);
        return h;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Indices — intercept to set curveId on forwarding/discounting curves
    // ═══════════════════════════════════════════════════════════════════

    Handle<IborIndex> iborIndex(const string& indexName,
                                const string& configuration = Market::defaultConfiguration) const override {
        auto h = inner_->iborIndex(indexName, configuration);
        if (!h.empty()) {
            auto idx = h.currentLink();
            if (idx) {
                ensureCurveId(idx->forwardingTermStructure(), "IndexCurve/" + indexName);
            }
        }
        return h;
    }

    Handle<SwapIndex> swapIndex(const string& indexName,
                                const string& configuration = Market::defaultConfiguration) const override {
        auto h = inner_->swapIndex(indexName, configuration);
        if (!h.empty()) {
            auto idx = h.currentLink();
            if (idx) {
                // Set curveId on the ibor index's forwarding curve
                auto ibor = idx->iborIndex();
                if (ibor) {
                    ensureCurveId(ibor->forwardingTermStructure(), "IndexCurve/" + ibor->name());
                }
                // Set curveId on the discounting curve (if exogenous)
                if (idx->exogenousDiscount()) {
                    ensureCurveId(idx->discountingTermStructure(), "SwapDiscount/" + indexName);
                }
            }
        }
        return h;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Equity curves — intercept to set curveId
    // ═══════════════════════════════════════════════════════════════════

    Handle<YieldTermStructure> equityDividendCurve(const string& eqName,
                                                    const string& configuration = Market::defaultConfiguration) const override {
        auto h = inner_->equityDividendCurve(eqName, configuration);
        ensureCurveId(h, "EquityDividend/" + eqName);
        return h;
    }

    Handle<YieldTermStructure> equityForecastCurve(const string& eqName,
                                                    const string& configuration = Market::defaultConfiguration) const override {
        auto h = inner_->equityForecastCurve(eqName, configuration);
        ensureCurveId(h, "EquityForecast/" + eqName);
        return h;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Vol surfaces — intercept to set curveId
    // ═══════════════════════════════════════════════════════════════════

    Handle<SwaptionVolatilityStructure> swaptionVol(const string& key,
                                                     const string& configuration = Market::defaultConfiguration) const override {
        return inner_->swaptionVol(key, configuration);
    }

    string shortSwapIndexBase(const string& key,
                              const string& configuration = Market::defaultConfiguration) const override {
        return inner_->shortSwapIndexBase(key, configuration);
    }

    string swapIndexBase(const string& key,
                         const string& configuration = Market::defaultConfiguration) const override {
        return inner_->swapIndexBase(key, configuration);
    }

    Handle<SwaptionVolatilityStructure> yieldVol(const string& securityID,
                                                  const string& configuration = Market::defaultConfiguration) const override {
        return inner_->yieldVol(securityID, configuration);
    }

    QuantLib::Handle<QuantExt::FxIndex> fxIndexImpl(const string& fxIndex,
                                                     const string& configuration = Market::defaultConfiguration) const override {
        return inner_->fxIndexImpl(fxIndex, configuration);
    }

    Handle<Quote> fxRateImpl(const string& ccypair,
                             const string& configuration = Market::defaultConfiguration) const override {
        // Must call Impl to avoid double AADCQuote wrapping
        // (Market::fxRate wraps in AADCQuote, calling inner_->fxRate would wrap twice)
        return inner_->fxRateImpl(ccypair, configuration);
    }

    Handle<Quote> fxSpotImpl(const string& ccypair,
                             const string& configuration = Market::defaultConfiguration) const override {
        return inner_->fxSpotImpl(ccypair, configuration);
    }

    Handle<BlackVolTermStructure> fxVolImpl(const string& ccypair,
                                            const string& configuration = Market::defaultConfiguration) const override {
        return inner_->fxVolImpl(ccypair, configuration);
    }

    Handle<QuantExt::CreditCurve> defaultCurve(const string& name,
                                                const string& configuration = Market::defaultConfiguration) const override {
        return inner_->defaultCurve(name, configuration);
    }

    Handle<Quote> recoveryRate(const string& name,
                               const string& configuration = Market::defaultConfiguration) const override {
        return inner_->recoveryRate(name, configuration);
    }

    Handle<Quote> conversionFactor(const string& name,
                                   const string& configuration = Market::defaultConfiguration) const override {
        return inner_->conversionFactor(name, configuration);
    }

    Handle<Quote> securityPrice(const string& name,
                                const string& configuration = Market::defaultConfiguration) const override {
        return inner_->securityPrice(name, configuration);
    }

    Handle<QuantExt::CreditVolCurve> cdsVol(const string& name,
                                             const string& configuration = Market::defaultConfiguration) const override {
        return inner_->cdsVol(name, configuration);
    }

    Handle<QuantExt::BaseCorrelationTermStructure> baseCorrelation(const string& name,
                                                                    const string& configuration = Market::defaultConfiguration) const override {
        return inner_->baseCorrelation(name, configuration);
    }

    Handle<OptionletVolatilityStructure> capFloorVol(const string& key,
                                                     const string& configuration = Market::defaultConfiguration) const override {
        return inner_->capFloorVol(key, configuration);
    }

    std::pair<std::string, QuantLib::Period> capFloorVolIndexBase(const string& key,
                                                                  const string& configuration = Market::defaultConfiguration) const override {
        return inner_->capFloorVolIndexBase(key, configuration);
    }

    Handle<QuantExt::YoYOptionletVolatilitySurface> yoyCapFloorVol(const string& indexName,
                                                                    const string& configuration = Market::defaultConfiguration) const override {
        return inner_->yoyCapFloorVol(indexName, configuration);
    }

    Handle<ZeroInflationIndex> zeroInflationIndex(const string& indexName,
                                                   const string& configuration = Market::defaultConfiguration) const override {
        return inner_->zeroInflationIndex(indexName, configuration);
    }

    Handle<YoYInflationIndex> yoyInflationIndex(const string& indexName,
                                                 const string& configuration = Market::defaultConfiguration) const override {
        return inner_->yoyInflationIndex(indexName, configuration);
    }

    Handle<QuantLib::CPIVolatilitySurface> cpiInflationCapFloorVolatilitySurface(const string& indexName,
                                                                                 const string& configuration = Market::defaultConfiguration) const override {
        return inner_->cpiInflationCapFloorVolatilitySurface(indexName, configuration);
    }

    Handle<Quote> equitySpot(const string& eqName,
                             const string& configuration = Market::defaultConfiguration) const override {
        return inner_->equitySpot(eqName, configuration);
    }

    Handle<QuantExt::EquityIndex2> equityCurve(const string& eqName,
                                                const string& configuration = Market::defaultConfiguration) const override {
        return inner_->equityCurve(eqName, configuration);
    }

    Handle<BlackVolTermStructure> equityVol(const string& eqName,
                                            const string& configuration = Market::defaultConfiguration) const override {
        return inner_->equityVol(eqName, configuration);
    }

    void refresh(const string& configuration) override {
        inner_->refresh(configuration);
    }

    Handle<Quote> securitySpread(const string& securityID,
                                 const string& configuration = Market::defaultConfiguration) const override {
        return inner_->securitySpread(securityID, configuration);
    }

    QuantLib::Handle<QuantExt::PriceTermStructure> commodityPriceCurve(const string& commodityName,
                                                                       const string& configuration = Market::defaultConfiguration) const override {
        return inner_->commodityPriceCurve(commodityName, configuration);
    }

    QuantLib::Handle<QuantExt::CommodityIndex> commodityIndex(const string& commodityName,
                                                               const string& configuration = Market::defaultConfiguration) const override {
        return inner_->commodityIndex(commodityName, configuration);
    }

    QuantLib::Handle<QuantLib::BlackVolTermStructure> commodityVolatility(const string& commodityName,
                                                                          const string& configuration = Market::defaultConfiguration) const override {
        return inner_->commodityVolatility(commodityName, configuration);
    }

    QuantLib::Handle<QuantExt::CorrelationTermStructure> correlationCurve(const string& index1, const string& index2,
                                                                          const string& configuration = Market::defaultConfiguration) const override {
        return inner_->correlationCurve(index1, index2, configuration);
    }

    Handle<Quote> cpr(const string& securityID,
                      const string& configuration = Market::defaultConfiguration) const override {
        return inner_->cpr(securityID, configuration);
    }

private:
    //! Set curveId on a yield term structure if not already set
    static void ensureCurveId(const Handle<YieldTermStructure>& h, const std::string& id) {
        if (!h.empty()) {
            auto p = h.currentLink();
            if (p && p->curveId().empty()) {
                p->setCurveId(id);
            }
        }
    }

protected:
    //! Convert YieldCurveType to string prefix.
    //! protected, not private: ThinRecordingMarket derives from this class and
    //! builds the same curve ids.
    static std::string yieldCurveTypeName(YieldCurveType type) {
        switch (type) {
            case YieldCurveType::Discount: return "Discount";
            case YieldCurveType::Yield: return "Yield";
            case YieldCurveType::EquityDividend: return "EquityDividend";
            default: return "Unknown";
        }
    }

    QuantLib::ext::shared_ptr<Market> inner_;
};

} // namespace analytics
} // namespace ore
