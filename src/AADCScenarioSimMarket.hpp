/*
 * AADC Scenario Sim Market
 *
 * Thin derived class that exposes simData_ (protected in ScenarioSimMarket)
 * for AADC input marking of spread quotes.
 */

#pragma once

#include <orea/scenario/scenariosimmarket.hpp>

namespace ore::analytics {

class AADCScenarioSimMarket : public ScenarioSimMarket {
public:
    using ScenarioSimMarket::ScenarioSimMarket;

    //! Access SimMarket spread quotes for AADC input marking
    const std::map<RiskFactorKey, QuantLib::ext::shared_ptr<QuantLib::SimpleQuote>>& simData() const {
        return simData_;
    }

    //! Access absolute sim data (actual market values for spreaded term structure base)
    const std::map<RiskFactorKey, QuantLib::Real>& absoluteSimData() const {
        return absoluteSimData_;
    }
};

} // namespace ore::analytics
