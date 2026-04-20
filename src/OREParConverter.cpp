/*! \file OREParConverter.cpp
    \brief Implementation of OREParConverter
*/

#include "OREParConverter.hpp"

#include <orea/scenario/scenariosimmarket.hpp>
#include <orea/scenario/sensitivityscenariogenerator.hpp>
#include <orea/scenario/deltascenariofactory.hpp>
#include <ored/utilities/log.hpp>

#include <ql/settings.hpp>

#include <boost/numeric/ublas/vector.hpp>
#include <sstream>

using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;
using namespace std;
namespace ublas = boost::numeric::ublas;

namespace aadc_liverisk {

OREParConverter::OREParConverter(ext::shared_ptr<OREConfig> config)
    : config_(std::move(config)) {
    QL_REQUIRE(config_, "OREParConverter: config is null");
    QL_REQUIRE(config_->sensitivityConfig(),
               "OREParConverter: sensitivityConfig not loaded — check ore.xml Analytics section");
    QL_REQUIRE(config_->simMarketParams(),
               "OREParConverter: simMarketParams not loaded — check marketConfigFile in sensitivity analytic");
}

void OREParConverter::build() {
    auto market = config_->market();
    QL_REQUIRE(market, "OREParConverter::build: market not built — call config->build() first");

    Date asof = Settings::instance().evaluationDate();
    auto simMarketParams = config_->simMarketParams();
    auto sensiData = config_->sensitivityConfig();

    // Get market configuration for sensitivity (typically "xois" or "default")
    auto& configs = config_->marketConfigurations();
    string marketConfig;
    auto it = configs.find(MarketContext::pricing);
    if (it != configs.end())
        marketConfig = it->second;

    // Disable par conversion for FX (FX sensitivities are already in natural units)
    set<RiskFactorKey::KeyType> typesDisabled = {RiskFactorKey::KeyType::FXSpot};

    // Step 1: Create par analysis and align pillars
    parAnalysis_ = ext::make_shared<ParSensitivityAnalysis>(
        asof, simMarketParams, *sensiData, marketConfig, true, typesDisabled);
    parAnalysis_->alignPillars();

    // Step 2: Build ScenarioSimMarket with shift scenarios (matching ORE's sensitivity analysis)
    auto simMarket = ext::make_shared<ScenarioSimMarket>(
        market, simMarketParams, marketConfig,
        *config_->curveConfigs(), *config_->todaysMarketParams(), true,
        sensiData->useSpreadedTermStructures(), false, true,
        config_->iborFallbackConfig());

    auto factory = ext::make_shared<DeltaScenarioFactory>(simMarket->baseScenario());
    auto generator = ext::make_shared<SensitivityScenarioGenerator>(
        sensiData, simMarket->baseScenario(), simMarketParams,
        simMarket, factory, true, "", false, simMarket->baseScenarioAbsolute());
    simMarket->scenarioGenerator() = generator;

    // Step 3: Compute par instrument sensitivities (builds the Jacobian)
    parAnalysis_->computeParInstrumentSensitivities(simMarket);

    // Step 4: Create converter (inverts the Jacobian)
    converter_ = ext::make_shared<ParSensitivityConverter>(
        parAnalysis_->parSensitivities(),
        parAnalysis_->shiftSizes());

    // Cache ordered keys for indexed access
    rawKeysVec_.assign(converter_->rawKeys().begin(), converter_->rawKeys().end());
    parKeysVec_.assign(converter_->parKeys().begin(), converter_->parKeys().end());

    // Build string lookup for convert(map)
    rawKeyIndex_.clear();
    for (size_t i = 0; i < rawKeysVec_.size(); ++i) {
        ostringstream oss;
        oss << rawKeysVec_[i];
        rawKeyIndex_[oss.str()] = i;
    }
}

map<string, double> OREParConverter::convert(const map<string, double>& zeroSensi) const {
    QL_REQUIRE(converter_, "OREParConverter::convert: Jacobian not built — call build() first");

    size_t n = rawKeysVec_.size();

    // Build zero sensitivity vector ordered by rawKeys.
    // Input keys may have format "Type/Name/Index/Tenor" while rawKeys are "Type/Name/Index".
    // Strip the trailing "/Tenor" for lookup.
    ublas::vector<Real> zeroVec(n, 0.0);
    for (auto& [key, val] : zeroSensi) {
        // Try exact match first
        auto it = rawKeyIndex_.find(key);
        if (it == rawKeyIndex_.end()) {
            // Strip last component (tenor label)
            auto pos = key.rfind('/');
            if (pos != string::npos)
                it = rawKeyIndex_.find(key.substr(0, pos));
        }
        if (it != rawKeyIndex_.end())
            zeroVec[it->second] = val;
    }

    // Convert
    ublas::vector<Real> parVec = converter_->convertSensitivity(zeroVec);

    // Build output map
    map<string, double> result;
    for (size_t i = 0; i < parKeysVec_.size(); ++i) {
        double val = AAD_PASSIVE(parVec[i]);
        if (abs(val) > 1e-20) {
            ostringstream oss;
            oss << parKeysVec_[i];
            result[oss.str()] = val;
        }
    }
    return result;
}

vector<double> OREParConverter::convertVector(const vector<double>& zeroSensi) const {
    QL_REQUIRE(converter_, "OREParConverter::convertVector: Jacobian not built — call build() first");

    size_t n = rawKeysVec_.size();
    QL_REQUIRE(zeroSensi.size() == n,
               "OREParConverter::convertVector: expected " << n << " values, got " << zeroSensi.size());

    ublas::vector<Real> zeroVec(n);
    for (size_t i = 0; i < n; ++i)
        zeroVec[i] = zeroSensi[i];

    ublas::vector<Real> parVec = converter_->convertSensitivity(zeroVec);

    vector<double> result(parVec.size());
    for (size_t i = 0; i < parVec.size(); ++i)
        result[i] = AAD_PASSIVE(parVec[i]);
    return result;
}

const vector<RiskFactorKey>& OREParConverter::rawKeys() const {
    QL_REQUIRE(converter_, "OREParConverter::rawKeys: not built");
    return rawKeysVec_;
}

const vector<RiskFactorKey>& OREParConverter::parKeys() const {
    QL_REQUIRE(converter_, "OREParConverter::parKeys: not built");
    return parKeysVec_;
}

string OREParConverter::rawKeyString(size_t index) const {
    QL_REQUIRE(index < rawKeysVec_.size(), "rawKeyString: index out of range");
    ostringstream oss;
    oss << rawKeysVec_[index];
    return oss.str();
}

string OREParConverter::parKeyString(size_t index) const {
    QL_REQUIRE(index < parKeysVec_.size(), "parKeyString: index out of range");
    ostringstream oss;
    oss << parKeysVec_[index];
    return oss.str();
}

size_t OREParConverter::size() const {
    return rawKeysVec_.size();
}

} // namespace aadc_liverisk
