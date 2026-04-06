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

#include "OREConfig.hpp"
#include "AADCMarket.hpp"

#include <ored/configuration/conventions.hpp>
#include <ored/configuration/currencyconfig.hpp>
#include <ored/utilities/calendaradjustmentconfig.hpp>
#include <ored/marketdata/csvloader.hpp>
#include <ored/marketdata/todaysmarket.hpp>
#include <ored/portfolio/referencedata.hpp>
#include <ored/utilities/parsers.hpp>
#include <ored/utilities/xmlutils.hpp>

#include <ql/settings.hpp>

#include <boost/filesystem.hpp>

#include <iomanip>
#include <iostream>
#include <sstream>

using namespace std;
using namespace QuantLib;
using namespace ore::data;

namespace ore {
namespace analytics {

OREConfig::OREConfig() {
    // Initialize with empty shared pointers
    conventions_ = QuantLib::ext::make_shared<Conventions>();
}

void OREConfig::fromOreXml(const std::string& oreXmlPath) {
    // Parse ore.xml to find paths to other config files
    XMLDocument doc(oreXmlPath);
    XMLNode* root = doc.getFirstNode("ORE");
    QL_REQUIRE(root, "ore.xml must have ORE root element");

    // Get base path for relative paths
    boost::filesystem::path basePath = boost::filesystem::path(oreXmlPath).parent_path();

    // Helper to get Parameter value from ore.xml format: <Parameter name="xyz">value</Parameter>
    auto getParameter = [](XMLNode* parent, const std::string& paramName, const std::string& defaultVal = "") -> std::string {
        if (!parent) return defaultVal;
        for (XMLNode* child = XMLUtils::getChildNode(parent, "Parameter"); child;
             child = XMLUtils::getNextSibling(child, "Parameter")) {
            std::string name = XMLUtils::getAttribute(child, "name");
            if (name == paramName) {
                return XMLUtils::getNodeValue(child);
            }
        }
        return defaultVal;
    };

    // Parse Setup section
    XMLNode* setup = XMLUtils::getChildNode(root, "Setup");
    if (setup) {
        // Get input path for relative file paths
        std::string inputPath = getParameter(setup, "inputPath", "");
        boost::filesystem::path inputBasePath = inputPath.empty() ? basePath : basePath / inputPath;

        // As-of date
        std::string asofStr = getParameter(setup, "asofDate", "");
        if (!asofStr.empty()) {
            setAsOfDate(asofStr);
        }

        // Base currency (from npv analytic)
        std::string baseCcy = getParameter(setup, "baseCurrency", "USD");
        setBaseCurrency(baseCcy);

        // Load configurations from file paths in Setup
        auto loadFromSetup = [&](const std::string& paramName, std::function<void(const std::string&)> loader) {
            std::string filePath = getParameter(setup, paramName, "");
            if (!filePath.empty()) {
                boost::filesystem::path fullPath = inputBasePath / filePath;
                if (boost::filesystem::exists(fullPath)) {
                    loader(fullPath.string());
                }
            }
        };

        // Load calendar adjustments first (defines custom calendars)
        loadFromSetup("calendarAdjustment", [&](const std::string& p) {
            CalendarAdjustmentConfig calendarConfig;
            calendarConfig.fromFile(p);
            std::cout << "OREConfig: Loaded calendar config from " << p << std::endl;
        });

        // Load currency configuration (defines custom currencies)
        loadFromSetup("currencyConfiguration", [&](const std::string& p) {
            CurrencyConfig currencyConfig;
            currencyConfig.fromFile(p);
            std::cout << "OREConfig: Loaded currency config from " << p << std::endl;
        });

        loadFromSetup("conventionsFile", [this](const std::string& p) { loadConventions(p); });
        loadFromSetup("curveConfigFile", [this](const std::string& p) { loadCurveConfig(p); });
        loadFromSetup("marketConfigFile", [this](const std::string& p) { loadMarketConfig(p); });
        loadFromSetup("pricingEnginesFile", [this](const std::string& p) { loadPricingEngine(p); });
        loadFromSetup("iborFallbackConfig", [this](const std::string& p) { loadIborFallbackConfig(p); });
        loadFromSetup("referenceDataFile", [this](const std::string& p) { loadRefData(p); });

        // Market data and fixings
        std::string marketDataFile = getParameter(setup, "marketDataFile", "");
        std::string fixingsFile = getParameter(setup, "fixingDataFile", "");

        if (!marketDataFile.empty()) {
            boost::filesystem::path mdPath = inputBasePath / marketDataFile;
            if (boost::filesystem::exists(mdPath)) {
                std::string fixingsFullPath = "";
                if (!fixingsFile.empty()) {
                    boost::filesystem::path fp = inputBasePath / fixingsFile;
                    if (boost::filesystem::exists(fp)) {
                        fixingsFullPath = fp.string();
                    }
                }
                loadMarketData(mdPath.string(), fixingsFullPath);
            }
        }
    }

    // Parse Markets section for market configurations (pricing, calibration, etc.)
    XMLNode* markets = XMLUtils::getChildNode(root, "Markets");
    if (markets) {
        std::string pricing = getParameter(markets, "pricing", "");
        std::string lgmcal = getParameter(markets, "lgmcalibration", "");
        std::string fxcal = getParameter(markets, "fxcalibration", "");
        std::string eqcal = getParameter(markets, "eqcalibration", "");
        if (!pricing.empty())
            marketConfigurations_[ore::data::MarketContext::pricing] = pricing;
        if (!lgmcal.empty())
            marketConfigurations_[ore::data::MarketContext::irCalibration] = lgmcal;
        if (!fxcal.empty())
            marketConfigurations_[ore::data::MarketContext::fxCalibration] = fxcal;
        if (!eqcal.empty())
            marketConfigurations_[ore::data::MarketContext::eqCalibration] = eqcal;
        if (!marketConfigurations_.empty()) {
            std::cout << "OREConfig: Loaded market configurations:";
            for (const auto& [ctx, cfg] : marketConfigurations_)
                std::cout << " " << static_cast<int>(ctx) << "=" << cfg;
            std::cout << std::endl;
        }
    }

    // Parse Analytics section for base currency
    XMLNode* analytics = XMLUtils::getChildNode(root, "Analytics");
    if (analytics) {
        // Look for NPV analytic to get base currency
        for (XMLNode* analytic = XMLUtils::getChildNode(analytics, "Analytic"); analytic;
             analytic = XMLUtils::getNextSibling(analytic, "Analytic")) {
            std::string type = XMLUtils::getAttribute(analytic, "type");
            if (type == "npv") {
                std::string baseCcy = getParameter(analytic, "baseCurrency", "");
                if (!baseCcy.empty()) {
                    setBaseCurrency(baseCcy);
                }
                break;
            }
        }

        // Check for sensitivity config
        // Determine input base path for Analytics files (same as Setup section)
        std::string analyticInputPath = "";
        XMLNode* setupForAnalytics = XMLUtils::getChildNode(root, "Setup");
        if (setupForAnalytics)
            analyticInputPath = getParameter(setupForAnalytics, "inputPath", "");
        boost::filesystem::path analyticBasePath = analyticInputPath.empty()
            ? basePath : basePath / analyticInputPath;

        for (XMLNode* analytic = XMLUtils::getChildNode(analytics, "Analytic"); analytic;
             analytic = XMLUtils::getNextSibling(analytic, "Analytic")) {
            std::string type = XMLUtils::getAttribute(analytic, "type");
            if (type == "sensitivity") {
                std::string sensiFile = getParameter(analytic, "sensitivityConfigFile", "");
                if (!sensiFile.empty()) {
                    boost::filesystem::path fullPath = analyticBasePath / sensiFile;
                    if (boost::filesystem::exists(fullPath)) {
                        loadSensitivityConfig(fullPath.string());
                    }
                }

                // Load SimMarket parameters (simmarket.xml)
                std::string simMarketFile = getParameter(analytic, "marketConfigFile", "");
                if (!simMarketFile.empty()) {
                    boost::filesystem::path smPath = analyticBasePath / simMarketFile;
                    if (boost::filesystem::exists(smPath)) {
                        loadSimMarketParams(smPath.string());
                    }
                }

                // Load per-analytic pricing engine (fallback if not in Setup)
                if (!pricingEngineData_) {
                    std::string engFile = getParameter(analytic, "pricingEnginesFile", "");
                    if (!engFile.empty()) {
                        boost::filesystem::path engPath = analyticBasePath / engFile;
                        if (boost::filesystem::exists(engPath)) {
                            loadPricingEngine(engPath.string());
                        }
                    }
                }
                break;
            }
        }
    }
}

void OREConfig::loadMarketConfig(const std::string& xmlPath) {
    todaysMarketParams_ = QuantLib::ext::make_shared<TodaysMarketParameters>();
    todaysMarketParams_->fromFile(xmlPath);
    std::cout << "OREConfig: Loaded market config from " << xmlPath << std::endl;
}

void OREConfig::loadMarketConfigFromString(const std::string& xml) {
    todaysMarketParams_ = QuantLib::ext::make_shared<TodaysMarketParameters>();
    todaysMarketParams_->fromXMLString(xml);
    std::cout << "OREConfig: Loaded market config from XML string" << std::endl;
}

void OREConfig::loadCurveConfig(const std::string& xmlPath) {
    curveConfigs_ = QuantLib::ext::make_shared<CurveConfigurations>();
    curveConfigs_->fromFile(xmlPath);
    std::cout << "OREConfig: Loaded curve config from " << xmlPath << std::endl;
}

void OREConfig::loadCurveConfigFromString(const std::string& xml) {
    curveConfigs_ = QuantLib::ext::make_shared<CurveConfigurations>();
    curveConfigs_->fromXMLString(xml);
    std::cout << "OREConfig: Loaded curve config from XML string" << std::endl;
}

void OREConfig::loadConventions(const std::string& xmlPath) {
    if (!conventions_)
        conventions_ = QuantLib::ext::make_shared<Conventions>();
    conventions_->fromFile(xmlPath);
    InstrumentConventions::instance().setConventions(conventions_);
    std::cout << "OREConfig: Loaded conventions from " << xmlPath << std::endl;
}

void OREConfig::loadConventionsFromString(const std::string& xml) {
    if (!conventions_)
        conventions_ = QuantLib::ext::make_shared<Conventions>();
    conventions_->fromXMLString(xml);
    InstrumentConventions::instance().setConventions(conventions_);
    std::cout << "OREConfig: Loaded conventions from XML string" << std::endl;
}

void OREConfig::loadPricingEngine(const std::string& xmlPath) {
    pricingEngineData_ = QuantLib::ext::make_shared<EngineData>();
    pricingEngineData_->fromFile(xmlPath);
    std::cout << "OREConfig: Loaded pricing engine from " << xmlPath << std::endl;
}

void OREConfig::loadPricingEngineFromString(const std::string& xml) {
    pricingEngineData_ = QuantLib::ext::make_shared<EngineData>();
    pricingEngineData_->fromXMLString(xml);
    std::cout << "OREConfig: Loaded pricing engine from XML string" << std::endl;
}

void OREConfig::loadSensitivityConfig(const std::string& xmlPath) {
    sensitivityConfig_ = QuantLib::ext::make_shared<SensitivityScenarioData>();
    sensitivityConfig_->fromFile(xmlPath);
    std::cout << "OREConfig: Loaded sensitivity config from " << xmlPath << std::endl;
}

void OREConfig::loadSensitivityConfigFromString(const std::string& xml) {
    sensitivityConfig_ = QuantLib::ext::make_shared<SensitivityScenarioData>();
    sensitivityConfig_->fromXMLString(xml);
    std::cout << "OREConfig: Loaded sensitivity config from XML string" << std::endl;
}

void OREConfig::loadSimMarketParams(const std::string& xmlPath) {
    simMarketParams_ = QuantLib::ext::make_shared<ScenarioSimMarketParameters>();
    simMarketParams_->fromFile(xmlPath);
    std::cout << "OREConfig: Loaded SimMarket params from " << xmlPath << std::endl;
}

void OREConfig::loadIborFallbackConfig(const std::string& xmlPath) {
    iborFallbackConfig_ = QuantLib::ext::make_shared<IborFallbackConfig>();
    iborFallbackConfig_->fromFile(xmlPath);
    std::cout << "OREConfig: Loaded IBOR fallback config from " << xmlPath << std::endl;
}

void OREConfig::loadIborFallbackConfigFromString(const std::string& xml) {
    iborFallbackConfig_ = QuantLib::ext::make_shared<IborFallbackConfig>();
    iborFallbackConfig_->fromXMLString(xml);
    std::cout << "OREConfig: Loaded IBOR fallback config from XML string" << std::endl;
}

void OREConfig::loadRefData(const std::string& xmlPath) {
    refDataManager_ = QuantLib::ext::make_shared<BasicReferenceDataManager>(xmlPath);
    std::cout << "OREConfig: Loaded reference data from " << xmlPath << std::endl;
}

void OREConfig::loadRefDataFromString(const std::string& xml) {
    QuantLib::ext::shared_ptr<BasicReferenceDataManager> basicRefData =
        QuantLib::ext::make_shared<BasicReferenceDataManager>();
    // Parse XML document and use fromXML
    XMLDocument doc;
    doc.fromXMLString(xml);
    XMLNode* root = doc.getFirstNode("ReferenceData");
    if (root) {
        basicRefData->fromXML(root);
    }
    refDataManager_ = basicRefData;
    std::cout << "OREConfig: Loaded reference data from XML string" << std::endl;
}

void OREConfig::loadMarketData(const std::string& marketDataPath, const std::string& fixingsPath) {
    QL_REQUIRE(asofDate_ != Date(), "OREConfig: As-of date must be set before loading market data");

    std::vector<std::string> marketDataFiles = {marketDataPath};
    std::vector<std::string> fixingFiles;
    if (!fixingsPath.empty()) {
        fixingFiles.push_back(fixingsPath);
    }

    loader_ = QuantLib::ext::make_shared<CSVLoader>(
        marketDataFiles, fixingFiles, /*implyTodaysFixings=*/true);

    std::cout << "OREConfig: Loaded market data from " << marketDataPath;
    if (!fixingsPath.empty())
        std::cout << " and fixings from " << fixingsPath;
    std::cout << std::endl;
}

void OREConfig::loadFixings(const std::string& fixingsPath) {
    QL_REQUIRE(loader_, "OREConfig: Market data must be loaded before loading fixings separately");
    // For CSVLoader, fixings are loaded together with market data
    // This method is a placeholder for InMemoryLoader use cases
    std::cout << "OREConfig: loadFixings called but fixings should be loaded with market data" << std::endl;
}

void OREConfig::setAsOfDate(const QuantLib::Date& date) {
    asofDate_ = date;
    Settings::instance().evaluationDate() = asofDate_;
    std::cout << "OREConfig: Set as-of date to " << asofDate_ << std::endl;
}

void OREConfig::setAsOfDate(const std::string& dateStr) {
    asofDate_ = parseDate(dateStr);
    Settings::instance().evaluationDate() = asofDate_;
    std::cout << "OREConfig: Set as-of date to " << asofDate_ << std::endl;
}

void OREConfig::build() {
    // Validate required configs
    QL_REQUIRE(asofDate_ != Date(), "OREConfig::build(): As-of date must be set");
    QL_REQUIRE(todaysMarketParams_, "OREConfig::build(): Market config must be loaded");
    QL_REQUIRE(curveConfigs_, "OREConfig::build(): Curve config must be loaded");
    QL_REQUIRE(loader_, "OREConfig::build(): Market data must be loaded");

    // Ensure evaluation date is set
    Settings::instance().evaluationDate() = asofDate_;

    // Set conventions if available
    if (conventions_) {
        InstrumentConventions::instance().setConventions(conventions_);
    }

    // Wrap loader in AADCLoader for AADC input marking during lazy builds
    aadcLoader_ = QuantLib::ext::make_shared<ore::data::AADCLoader>(loader_, asofDate_);

    auto fallbackConfig = iborFallbackConfig_
        ? iborFallbackConfig_
        : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig());

    // Build TodaysMarket in lazy mode with quote linkage preserved.
    // Curves/vols are NOT built here — they're built on-demand during recording,
    // which allows AADCLoader to mark accessed quotes as AADC inputs.
    auto todaysMarket = QuantLib::ext::make_shared<TodaysMarket>(
        asofDate_,
        todaysMarketParams_,
        aadcLoader_,
        curveConfigs_,
        /*continueOnError=*/true,
        /*loadFixings=*/true,
        /*lazyBuild=*/true,
        refDataManager_,
        /*preserveQuoteLinkage=*/true,
        fallbackConfig);

    // Wrap in AADCMarket to ensure curveId is set on yield curves
    market_ = QuantLib::ext::make_shared<AADCMarket>(todaysMarket);

    std::cout << "OREConfig::build(): Built TodaysMarket (lazy, AADCLoader) for " << asofDate_ << std::endl;

    // Build EngineFactory if pricing engine config is available
    if (pricingEngineData_) {
        engineFactory_ = QuantLib::ext::make_shared<EngineFactory>(
            pricingEngineData_,
            market_,
            marketConfigurations_,
            refDataManager_,
            fallbackConfig);

        std::cout << "OREConfig::build(): Built EngineFactory" << std::endl;
    }

    // Build risk IDs if sensitivity config is loaded
    if (sensitivityConfig_) {
        buildRiskIds();
    }
}

void OREConfig::resetMarketForRecording() {
    QL_REQUIRE(aadcLoader_, "OREConfig::resetMarketForRecording: must call build() first");

    auto fallbackConfig = iborFallbackConfig_
        ? iborFallbackConfig_
        : QuantLib::ext::make_shared<IborFallbackConfig>(IborFallbackConfig::defaultConfig());

    // Create fresh TodaysMarket in lazy mode (cheap: only dep graph + fixings + FX quotes)
    auto todaysMarket = QuantLib::ext::make_shared<TodaysMarket>(
        asofDate_,
        todaysMarketParams_,
        aadcLoader_,
        curveConfigs_,
        /*continueOnError=*/true,
        /*loadFixings=*/true,
        /*lazyBuild=*/true,
        refDataManager_,
        /*preserveQuoteLinkage=*/true,
        fallbackConfig);

    market_ = QuantLib::ext::make_shared<AADCMarket>(todaysMarket);

    // Rebuild EngineFactory with new market
    if (pricingEngineData_) {
        engineFactory_ = QuantLib::ext::make_shared<EngineFactory>(
            pricingEngineData_,
            market_,
            marketConfigurations_,
            refDataManager_,
            fallbackConfig);
    }
}

void OREConfig::buildRiskIds() {
    QL_REQUIRE(sensitivityConfig_, "OREConfig::buildRiskIds(): Sensitivity config must be loaded first");

    // Note: Do NOT clear riskIds_ here - user-provided IDs should be preserved
    // riskIds_.clear();

    // Helper to convert Period to string (e.g., "5Y", "6M")
    auto periodToString = [](const Period& p) -> std::string {
        std::ostringstream oss;
        oss << p;
        return oss.str();
    };

    // 1. Discount curves: DiscountCurve/{ccy}/{tenor}
    for (const auto& [ccy, shiftData] : sensitivityConfig_->discountCurveShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "DiscountCurve/" + ccy + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 2. Index curves: IndexCurve/{index}/{tenor}
    for (const auto& [index, shiftData] : sensitivityConfig_->indexCurveShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "IndexCurve/" + index + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 3. Yield curves: YieldCurve/{name}/{tenor}
    for (const auto& [name, shiftData] : sensitivityConfig_->yieldCurveShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "YieldCurve/" + name + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 4. FX spots: FxSpot/{ccypair}
    for (const auto& [ccypair, shiftData] : sensitivityConfig_->fxShiftData()) {
        std::string riskId = "FxSpot/" + ccypair;
        riskIds_.getOrAllocate(riskId);
    }

    // 5. FX volatilities: FxVol/{ccypair}/{expiry}
    for (const auto& [ccypair, shiftData] : sensitivityConfig_->fxVolShiftData()) {
        for (const auto& expiry : shiftData->shiftExpiries) {
            std::string riskId = "FxVol/" + ccypair + "/" + periodToString(expiry);
            riskIds_.getOrAllocate(riskId);
        }
    }

    // 6. Swaption volatilities: SwaptionVol/{ccy}/{expiry}/{term}
    for (const auto& [ccy, shiftData] : sensitivityConfig_->swaptionVolShiftData()) {
        for (const auto& expiry : shiftData->shiftExpiries) {
            for (const auto& term : shiftData->shiftTerms) {
                std::string riskId = "SwaptionVol/" + ccy + "/" + periodToString(expiry) + "/" + periodToString(term);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 7. Cap/Floor volatilities: CapFloorVol/{ccy}/{expiry}/{strike}
    for (const auto& [ccy, shiftData] : sensitivityConfig_->capFloorVolShiftData()) {
        for (const auto& expiry : shiftData->shiftExpiries) {
            for (const auto& strike : shiftData->shiftStrikes) {
                std::ostringstream strikeStr;
                strikeStr << std::fixed << std::setprecision(4) << strike;
                std::string riskId = "CapFloorVol/" + ccy + "/" + periodToString(expiry) + "/" + strikeStr.str();
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 8. CDS volatilities: CDSVol/{name}/{expiry}
    for (const auto& [name, shiftData] : sensitivityConfig_->cdsVolShiftData()) {
        for (const auto& expiry : shiftData->shiftExpiries) {
            std::string riskId = "CDSVol/" + name + "/" + periodToString(expiry);
            riskIds_.getOrAllocate(riskId);
        }
    }

    // 9. Credit curves: CreditCurve/{name}/{tenor}
    for (const auto& [name, shiftData] : sensitivityConfig_->creditCurveShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "CreditCurve/" + name + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 10. Equity spots: EquitySpot/{equity}
    for (const auto& [equity, shiftData] : sensitivityConfig_->equityShiftData()) {
        std::string riskId = "EquitySpot/" + equity;
        riskIds_.getOrAllocate(riskId);
    }

    // 11. Equity volatilities: EquityVol/{equity}/{expiry}
    for (const auto& [equity, shiftData] : sensitivityConfig_->equityVolShiftData()) {
        for (const auto& expiry : shiftData->shiftExpiries) {
            std::string riskId = "EquityVol/" + equity + "/" + periodToString(expiry);
            riskIds_.getOrAllocate(riskId);
        }
    }

    // 12. Zero inflation curves: ZeroInflation/{index}/{tenor}
    for (const auto& [index, shiftData] : sensitivityConfig_->zeroInflationCurveShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "ZeroInflation/" + index + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 13. YoY inflation curves: YYInflation/{index}/{tenor}
    for (const auto& [index, shiftData] : sensitivityConfig_->yoyInflationCurveShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "YYInflation/" + index + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 14. Dividend yield curves: DividendYield/{equity}/{tenor}
    for (const auto& [equity, shiftData] : sensitivityConfig_->dividendYieldShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "DividendYield/" + equity + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 15. Base correlations: BaseCorrelation/{index}/{term}/{lossLevel}
    for (const auto& [indexName, shiftData] : sensitivityConfig_->baseCorrelationShiftData()) {
        for (const auto& term : shiftData->shiftTerms) {
            for (const auto& lossLevel : shiftData->shiftLossLevels) {
                std::ostringstream lossStr;
                lossStr << std::fixed << std::setprecision(2) << lossLevel;
                std::string riskId = "BaseCorrelation/" + indexName + "/" + periodToString(term) + "/" + lossStr.str();
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 16. Security spreads: SecuritySpread/{security}
    for (const auto& [security, shiftData] : sensitivityConfig_->securityShiftData()) {
        std::string riskId = "SecuritySpread/" + security;
        riskIds_.getOrAllocate(riskId);
    }

    // 17. Commodity curves: CommodityCurve/{commodity}/{tenor}
    for (const auto& [commodity, shiftData] : sensitivityConfig_->commodityCurveShiftData()) {
        auto curveData = QuantLib::ext::dynamic_pointer_cast<SensitivityScenarioData::CurveShiftData>(shiftData);
        if (curveData) {
            for (const auto& tenor : curveData->shiftTenors) {
                std::string riskId = "CommodityCurve/" + commodity + "/" + periodToString(tenor);
                riskIds_.getOrAllocate(riskId);
            }
        }
    }

    // 18. Commodity volatilities: CommodityVol/{commodity}/{expiry}
    for (const auto& [commodity, shiftData] : sensitivityConfig_->commodityVolShiftData()) {
        for (const auto& expiry : shiftData->shiftExpiries) {
            std::string riskId = "CommodityVol/" + commodity + "/" + periodToString(expiry);
            riskIds_.getOrAllocate(riskId);
        }
    }

    std::cout << "OREConfig::buildRiskIds(): Registered " << riskIds_.idToString.size() << " risk IDs" << std::endl;
}

std::vector<int64_t> OREConfig::getRiskIdsByType(const std::string& riskType) const {
    std::vector<int64_t> result;
    std::string prefix = riskType + "/";
    for (const auto& [id, name] : riskIds_.idToString) {
        if (name.compare(0, prefix.size(), prefix) == 0) {
            result.push_back(id);
        }
    }
    return result;
}

std::vector<std::string> OREConfig::getRiskNamesByType(const std::string& riskType) const {
    std::vector<std::string> result;
    std::string prefix = riskType + "/";
    for (const auto& [id, name] : riskIds_.idToString) {
        if (name.compare(0, prefix.size(), prefix) == 0) {
            result.push_back(name);
        }
    }
    return result;
}

void OREConfig::registerRiskIds(const std::map<std::string, int64_t>& riskIdMapping) {
    riskIds_.registerAll(riskIdMapping);
    std::cout << "OREConfig::registerRiskIds(): Registered " << riskIdMapping.size()
              << " user-provided risk IDs (total: " << riskIds_.idToString.size() << ")" << std::endl;
}

void OREConfig::registerRiskId(const std::string& riskName, int64_t riskId) {
    riskIds_.registerWithId(riskName, riskId);
}

} // namespace analytics
} // namespace ore
