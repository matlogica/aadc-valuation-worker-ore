/*
 Copyright (C) 2024 Quaternion Risk Management Ltd
 All rights reserved.

 This file is part of ORE, a free-software/open-source library
 for transparent pricing and risk analysis - http://opensourcerisk.org

 ORE is free software: you can redistribute it and/or modify it
 under the terms of the Modified BSD License.  You should have received a
 copy of the license along with this program.
 The license is also available online at <http://opensourcerisk.org>

 This program is distributed on the basis that it will form a useful
 contribution to risk analytics and model standardisation, but WITHOUT
 ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 FITNESS FOR A PARTICULAR PURPOSE. See the license for more details.
*/

/*! \file orea/aadc/OREConfig.hpp
    \brief OREConfig - Configuration and ID Registry for AADC Live Risk
*/

#pragma once

#include <ql/time/date.hpp>
#include <ql/shared_ptr.hpp>

#include <ored/configuration/conventions.hpp>
#include <ored/configuration/curveconfigurations.hpp>
#include <ored/configuration/iborfallbackconfig.hpp>
#include <ored/marketdata/aadcloader.hpp>
#include <ored/marketdata/loader.hpp>
#include <ored/marketdata/todaysmarketparameters.hpp>
#include <ored/marketdata/market.hpp>
#include <ored/portfolio/enginedata.hpp>
#include <ored/portfolio/enginefactory.hpp>
#include <ored/portfolio/referencedata.hpp>
#include <orea/scenario/sensitivityscenariodata.hpp>
#include <orea/scenario/scenariosimmarketparameters.hpp>

#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace ore {
namespace analytics {

using namespace ore::data;

//! Configuration and ID Registry for AADC Live Risk Module
/*!
 * OREConfig holds all the configuration needed to build TodaysMarket
 * and EngineFactory, plus ID registries for market inputs and risk factors.
 */
class OREConfig {
public:
    //! ID Registry with auto-allocation
    struct IdRegistry {
        std::unordered_map<int64_t, std::string> idToString;
        std::unordered_map<std::string, int64_t> stringToId;
        int64_t nextId = 1;

        //! Get existing ID or allocate new one
        int64_t getOrAllocate(const std::string& stringId) {
            auto it = stringToId.find(stringId);
            if (it != stringToId.end())
                return it->second;
            int64_t id = nextId++;
            idToString[id] = stringId;
            stringToId[stringId] = id;
            return id;
        }

        //! Get string ID by numeric ID (throws if not found)
        const std::string& getString(int64_t id) const {
            auto it = idToString.find(id);
            QL_REQUIRE(it != idToString.end(), "IdRegistry: unknown id " << id);
            return it->second;
        }

        //! Get numeric ID by string ID (returns -1 if not found)
        int64_t getId(const std::string& stringId) const {
            auto it = stringToId.find(stringId);
            return (it != stringToId.end()) ? it->second : -1;
        }

        //! Check if string ID exists
        bool has(const std::string& stringId) const {
            return stringToId.find(stringId) != stringToId.end();
        }

        //! Clear all mappings
        void clear() {
            idToString.clear();
            stringToId.clear();
            nextId = 1;
        }

        //! Get all string IDs
        std::vector<std::string> allStringIds() const {
            std::vector<std::string> result;
            result.reserve(stringToId.size());
            for (const auto& [str, id] : stringToId)
                result.push_back(str);
            return result;
        }

        //! Get all numeric IDs
        std::vector<int64_t> allIds() const {
            std::vector<int64_t> result;
            result.reserve(idToString.size());
            for (const auto& [id, str] : idToString)
                result.push_back(id);
            return result;
        }

        //! Register a specific ID for a string (throws if string already has different ID)
        void registerWithId(const std::string& stringId, int64_t id) {
            auto it = stringToId.find(stringId);
            if (it != stringToId.end()) {
                QL_REQUIRE(it->second == id,
                    "IdRegistry: string '" << stringId << "' already has ID " << it->second
                    << ", cannot register with ID " << id);
                return; // Already registered with same ID
            }
            // Check if ID is already used for different string
            auto idIt = idToString.find(id);
            QL_REQUIRE(idIt == idToString.end(),
                "IdRegistry: ID " << id << " already used for '" << idIt->second
                << "', cannot register for '" << stringId << "'");

            idToString[id] = stringId;
            stringToId[stringId] = id;
            if (id >= nextId) {
                nextId = id + 1;
            }
        }

        //! Register multiple IDs from a map
        void registerAll(const std::map<std::string, int64_t>& mapping) {
            for (const auto& [str, id] : mapping) {
                registerWithId(str, id);
            }
        }
    };

    //! Constructor
    OREConfig();

    //! Destructor
    ~OREConfig() = default;

    // ═══════════════════════════════════════════════════════════════════
    // Configuration Loading Methods
    // ═══════════════════════════════════════════════════════════════════

    //! Load all configs from ore.xml master file
    void fromOreXml(const std::string& oreXmlPath);

    //! Load TodaysMarket configuration from XML file
    void loadMarketConfig(const std::string& xmlPath);

    //! Load TodaysMarket configuration from XML string
    void loadMarketConfigFromString(const std::string& xml);

    //! Load curve configurations from XML file
    void loadCurveConfig(const std::string& xmlPath);

    //! Load curve configurations from XML string
    void loadCurveConfigFromString(const std::string& xml);

    //! Load conventions from XML file
    void loadConventions(const std::string& xmlPath);

    //! Load conventions from XML string
    void loadConventionsFromString(const std::string& xml);

    //! Load pricing engine configuration from XML file
    void loadPricingEngine(const std::string& xmlPath);

    //! Load pricing engine configuration from XML string
    void loadPricingEngineFromString(const std::string& xml);

    //! Load sensitivity scenario data from XML file
    void loadSensitivityConfig(const std::string& xmlPath);

    //! Load sensitivity scenario data from XML string
    void loadSensitivityConfigFromString(const std::string& xml);

    //! Load ScenarioSimMarket parameters from XML file (simmarket.xml)
    void loadSimMarketParams(const std::string& xmlPath);

    //! Load IBOR fallback configuration from XML file
    void loadIborFallbackConfig(const std::string& xmlPath);

    //! Load IBOR fallback configuration from XML string
    void loadIborFallbackConfigFromString(const std::string& xml);

    //! Load reference data from XML file
    void loadRefData(const std::string& xmlPath);

    //! Load reference data from XML string
    void loadRefDataFromString(const std::string& xml);

    //! Load market data from CSV files
    void loadMarketData(const std::string& marketDataPath, const std::string& fixingsPath = "");

    //! Load fixings from CSV file
    void loadFixings(const std::string& fixingsPath);

    //! Set the as-of date
    void setAsOfDate(const QuantLib::Date& date);

    //! Set the as-of date from string (format: YYYY-MM-DD)
    void setAsOfDate(const std::string& dateStr);

    //! Set the base currency
    void setBaseCurrency(const std::string& ccy) { baseCurrency_ = ccy; }

    // ═══════════════════════════════════════════════════════════════════
    // Build Methods
    // ═══════════════════════════════════════════════════════════════════

    //! Build TodaysMarket and EngineFactory from loaded configs
    /*!
     * Creates TodaysMarket with lazyBuild=true and preserveQuoteLinkage=true,
     * wrapped in AADCLoader for AADC input marking during recording.
     */
    void build();

    //! Reset market for a new AADC recording session
    /*!
     * Creates a fresh TodaysMarket in lazy mode (cheap — only dep graph + fixings).
     * Call before each recording so that lazy builds happen inside recording,
     * allowing AADCLoader to mark quotes as AADC inputs.
     */
    void resetMarketForRecording();

    //! Check if the market has been built
    bool isBuilt() const { return market_ != nullptr; }

    // ═══════════════════════════════════════════════════════════════════
    // Accessors for Loaded Configs
    // ═══════════════════════════════════════════════════════════════════

    const QuantLib::ext::shared_ptr<TodaysMarketParameters>& todaysMarketParams() const { return todaysMarketParams_; }
    const QuantLib::ext::shared_ptr<CurveConfigurations>& curveConfigs() const { return curveConfigs_; }
    const QuantLib::ext::shared_ptr<Conventions>& conventions() const { return conventions_; }
    const QuantLib::ext::shared_ptr<EngineData>& pricingEngineData() const { return pricingEngineData_; }
    const QuantLib::ext::shared_ptr<SensitivityScenarioData>& sensitivityConfig() const { return sensitivityConfig_; }
    const QuantLib::ext::shared_ptr<ScenarioSimMarketParameters>& simMarketParams() const { return simMarketParams_; }
    const QuantLib::ext::shared_ptr<Loader>& loader() const { return loader_; }
    const QuantLib::ext::shared_ptr<ore::data::AADCLoader>& aadcLoader() const { return aadcLoader_; }
    const QuantLib::ext::shared_ptr<ReferenceDataManager>& refDataManager() const { return refDataManager_; }
    const QuantLib::ext::shared_ptr<IborFallbackConfig>& iborFallbackConfig() const { return iborFallbackConfig_; }

    // ═══════════════════════════════════════════════════════════════════
    // Accessors for Built Objects
    // ═══════════════════════════════════════════════════════════════════

    const QuantLib::ext::shared_ptr<Market>& market() const { return market_; }
    const std::map<ore::data::MarketContext, std::string>& marketConfigurations() const { return marketConfigurations_; }
    const QuantLib::ext::shared_ptr<EngineFactory>& engineFactory() const { return engineFactory_; }
    const QuantLib::Date& asOfDate() const { return asofDate_; }
    const std::string& baseCurrency() const { return baseCurrency_; }

    // ═══════════════════════════════════════════════════════════════════
    // ID Registry Accessors
    // ═══════════════════════════════════════════════════════════════════

    //! Get market input ID registry (zero rates + FX)
    IdRegistry& marketInputIds() { return marketInputIds_; }
    const IdRegistry& marketInputIds() const { return marketInputIds_; }

    //! Get risk ID registry (buckets or fine-grained)
    IdRegistry& riskIds() { return riskIds_; }
    const IdRegistry& riskIds() const { return riskIds_; }

    // ═══════════════════════════════════════════════════════════════════
    // ID Convenience Methods
    // ═══════════════════════════════════════════════════════════════════

    //! Get or allocate market input ID
    int64_t getMarketInputId(const std::string& inputName) { return marketInputIds_.getOrAllocate(inputName); }

    //! Get market input name by ID
    const std::string& getMarketInputName(int64_t id) const { return marketInputIds_.getString(id); }

    //! Get or allocate risk ID
    int64_t getRiskId(const std::string& riskName) { return riskIds_.getOrAllocate(riskName); }

    //! Get risk name by ID
    const std::string& getRiskName(int64_t id) const { return riskIds_.getString(id); }

    // ═══════════════════════════════════════════════════════════════════
    // Risk ID Registry Methods (from sensitivity.xml)
    // ═══════════════════════════════════════════════════════════════════

    //! Build risk IDs from loaded sensitivity config
    /*!
     * Parses sensitivityConfig_ and registers all risk bucket IDs in riskIds_ registry.
     * Must be called after loadSensitivityConfig().
     *
     * Risk ID format: {RiskType}/{Identifier}/{Bucket}
     * Examples:
     *   - DiscountCurve/EUR/5Y
     *   - IndexCurve/EUR-EURIBOR-6M/10Y
     *   - FxSpot/USDEUR
     *   - SwaptionVol/EUR/5Y/10Y
     */
    void buildRiskIds();

    //! Get total number of risk IDs
    size_t getRiskIdCount() const { return riskIds_.idToString.size(); }

    //! Get all risk IDs
    std::vector<int64_t> getAllRiskIds() const { return riskIds_.allIds(); }

    //! Get all risk ID names
    std::vector<std::string> getAllRiskNames() const { return riskIds_.allStringIds(); }

    //! Get risk IDs filtered by type prefix (e.g., "DiscountCurve", "FxSpot")
    std::vector<int64_t> getRiskIdsByType(const std::string& riskType) const;

    //! Get risk ID names filtered by type prefix
    std::vector<std::string> getRiskNamesByType(const std::string& riskType) const;

    //! Register user-provided risk IDs (key -> id mapping)
    /*!
     * Allows users to supply their own risk ID mappings instead of auto-allocation.
     * Useful when risk IDs must match an external system.
     *
     * \param riskIdMapping Map of risk name strings to numeric IDs
     *
     * Example:
     *   config.registerRiskIds({
     *     {"DiscountCurve/EUR/5Y", 100},
     *     {"DiscountCurve/EUR/10Y", 101},
     *     {"FxSpot/EURUSD", 200}
     *   });
     */
    void registerRiskIds(const std::map<std::string, int64_t>& riskIdMapping);

    //! Register a single risk ID
    void registerRiskId(const std::string& riskName, int64_t riskId);

private:
    // ─────────────────────────────────────────────────────────────────
    // Loaded XML configs (before build)
    // ─────────────────────────────────────────────────────────────────
    QuantLib::ext::shared_ptr<TodaysMarketParameters> todaysMarketParams_;
    QuantLib::ext::shared_ptr<CurveConfigurations> curveConfigs_;
    QuantLib::ext::shared_ptr<Conventions> conventions_;
    QuantLib::ext::shared_ptr<EngineData> pricingEngineData_;
    QuantLib::ext::shared_ptr<SensitivityScenarioData> sensitivityConfig_;
    QuantLib::ext::shared_ptr<ScenarioSimMarketParameters> simMarketParams_;
    QuantLib::ext::shared_ptr<Loader> loader_;
    QuantLib::ext::shared_ptr<ReferenceDataManager> refDataManager_;
    QuantLib::ext::shared_ptr<IborFallbackConfig> iborFallbackConfig_;

    // ─────────────────────────────────────────────────────────────────
    // Built objects (after build())
    // ─────────────────────────────────────────────────────────────────
    QuantLib::ext::shared_ptr<Market> market_;
    QuantLib::ext::shared_ptr<EngineFactory> engineFactory_;
    QuantLib::ext::shared_ptr<ore::data::AADCLoader> aadcLoader_;  // wraps loader_ for AADC input marking
    QuantLib::Date asofDate_;
    std::string baseCurrency_ = "USD";
    std::map<ore::data::MarketContext, std::string> marketConfigurations_;  // e.g. pricing → "xois"

    // ─────────────────────────────────────────────────────────────────
    // ID Registries with auto-allocation
    // ─────────────────────────────────────────────────────────────────
    IdRegistry marketInputIds_;  // Zero rates + FX
    IdRegistry riskIds_;         // Buckets or fine-grained
};

} // namespace analytics
} // namespace ore
