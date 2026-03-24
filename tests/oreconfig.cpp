/*
*/

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "OREConfig.hpp"
#include <orea/app/initbuilders.hpp>

#include <ored/portfolio/portfolio.hpp>
#include <ored/portfolio/trade.hpp>

#include <ql/time/date.hpp>
#include <ql/indexes/indexmanager.hpp>

#include <iostream>

using namespace std;
using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;

BOOST_AUTO_TEST_SUITE(OREConfigTestSuite)

// Helper to get base path for test data
namespace {
    string getTestDataPath() {
        // Navigate from test directory to Examples/Input
        boost::filesystem::path testPath(__FILE__);
        boost::filesystem::path basePath = testPath.parent_path().parent_path().parent_path().parent_path() / "ore" / "Examples" / "Input";
        return basePath.string();
    }

    string getExample1Path() {
        boost::filesystem::path testPath(__FILE__);
        boost::filesystem::path basePath = testPath.parent_path().parent_path().parent_path().parent_path() / "ore" / "Examples" / "Legacy" / "Example_1" / "Input";
        return basePath.string();
    }
}

BOOST_AUTO_TEST_CASE(testIdRegistry) {
    BOOST_TEST_MESSAGE("Testing OREConfig::IdRegistry...");

    OREConfig::IdRegistry registry;

    // Test auto-allocation
    int64_t id1 = registry.getOrAllocate("EUR-ESTR");
    BOOST_CHECK_EQUAL(id1, 1);

    int64_t id2 = registry.getOrAllocate("USD-SOFR");
    BOOST_CHECK_EQUAL(id2, 2);

    // Test idempotency
    int64_t id1_again = registry.getOrAllocate("EUR-ESTR");
    BOOST_CHECK_EQUAL(id1_again, id1);

    // Test getString
    BOOST_CHECK_EQUAL(registry.getString(id1), "EUR-ESTR");
    BOOST_CHECK_EQUAL(registry.getString(id2), "USD-SOFR");

    // Test getId
    BOOST_CHECK_EQUAL(registry.getId("EUR-ESTR"), id1);
    BOOST_CHECK_EQUAL(registry.getId("UNKNOWN"), -1);

    // Test has
    BOOST_CHECK(registry.has("EUR-ESTR"));
    BOOST_CHECK(!registry.has("UNKNOWN"));

    // Test allStringIds and allIds
    auto allStrings = registry.allStringIds();
    BOOST_CHECK_EQUAL(allStrings.size(), 2u);

    auto allIds = registry.allIds();
    BOOST_CHECK_EQUAL(allIds.size(), 2u);

    // Test clear
    registry.clear();
    BOOST_CHECK(!registry.has("EUR-ESTR"));
    BOOST_CHECK_EQUAL(registry.getId("EUR-ESTR"), -1);

    // Test that nextId resets
    int64_t id_after_clear = registry.getOrAllocate("NEW-CURVE");
    BOOST_CHECK_EQUAL(id_after_clear, 1);
}

BOOST_AUTO_TEST_CASE(testOREConfigLoadConfigs) {
    BOOST_TEST_MESSAGE("Testing OREConfig individual config loading...");

    string inputPath = getTestDataPath();
    boost::filesystem::path basePath(inputPath);

    // Skip test if data files don't exist
    if (!boost::filesystem::exists(basePath / "conventions.xml")) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found at " << inputPath);
        return;
    }

    OREConfig config;

    // Test setting as-of date
    config.setAsOfDate("2016-02-05");
    BOOST_CHECK(config.asOfDate() == Date(5, February, 2016));

    // Test setting base currency
    config.setBaseCurrency("EUR");
    BOOST_CHECK_EQUAL(config.baseCurrency(), "EUR");

    // Test loading conventions
    BOOST_CHECK_NO_THROW(config.loadConventions((basePath / "conventions.xml").string()));
    BOOST_CHECK(config.conventions() != nullptr);

    // Test loading curve config
    BOOST_CHECK_NO_THROW(config.loadCurveConfig((basePath / "curveconfig.xml").string()));
    BOOST_CHECK(config.curveConfigs() != nullptr);

    // Test loading market config
    BOOST_CHECK_NO_THROW(config.loadMarketConfig((basePath / "todaysmarket.xml").string()));
    BOOST_CHECK(config.todaysMarketParams() != nullptr);

    // Test loading pricing engine
    BOOST_CHECK_NO_THROW(config.loadPricingEngine((basePath / "pricingengine.xml").string()));
    BOOST_CHECK(config.pricingEngineData() != nullptr);

    // Test loading market data
    BOOST_CHECK_NO_THROW(config.loadMarketData(
        (basePath / "market_20160205_flat.txt").string(),
        (basePath / "fixings_20160205.txt").string()));
    BOOST_CHECK(config.loader() != nullptr);
}

BOOST_AUTO_TEST_CASE(testOREConfigBuild) {
    BOOST_TEST_MESSAGE("Testing OREConfig::build()...");

    // Clear stale global state from previous test suites
    IndexManager::instance().clearHistories();

    string inputPath = getTestDataPath();
    boost::filesystem::path basePath(inputPath);

    // Skip test if data files don't exist
    if (!boost::filesystem::exists(basePath / "conventions.xml")) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found at " << inputPath);
        return;
    }

    OREConfig config;

    // Set up configuration
    config.setAsOfDate("2016-02-05");
    config.setBaseCurrency("EUR");
    config.loadConventions((basePath / "conventions.xml").string());
    config.loadCurveConfig((basePath / "curveconfig.xml").string());
    config.loadMarketConfig((basePath / "todaysmarket.xml").string());
    config.loadPricingEngine((basePath / "pricingengine.xml").string());
    config.loadMarketData(
        (basePath / "market_20160205_flat.txt").string(),
        (basePath / "fixings_20160205.txt").string());

    // Test that market is not built yet
    BOOST_CHECK(!config.isBuilt());

    // Build the market
    BOOST_CHECK_NO_THROW(config.build());

    // Verify market is built
    BOOST_CHECK(config.isBuilt());
    BOOST_CHECK(config.market() != nullptr);
    BOOST_CHECK(config.engineFactory() != nullptr);

    BOOST_TEST_MESSAGE("Market built successfully for " << config.asOfDate());
}

BOOST_AUTO_TEST_CASE(testOREConfigIdRegistries) {
    BOOST_TEST_MESSAGE("Testing OREConfig ID registries...");

    OREConfig config;

    // Test market input IDs
    int64_t id1 = config.getMarketInputId("DF/EUR-ESTR/2Y");
    int64_t id2 = config.getMarketInputId("DF/USD-SOFR/1Y");
    BOOST_CHECK(id1 > 0);
    BOOST_CHECK(id2 > 0);
    BOOST_CHECK(id1 != id2);

    // Test lookup
    BOOST_CHECK_EQUAL(config.getMarketInputName(id1), "DF/EUR-ESTR/2Y");
    BOOST_CHECK_EQUAL(config.getMarketInputName(id2), "DF/USD-SOFR/1Y");

    // Test risk IDs
    int64_t riskId1 = config.getRiskId("IR/EUR-ESTR/1Y");
    int64_t riskId2 = config.getRiskId("IR/EUR-ESTR/2Y");
    BOOST_CHECK(riskId1 > 0);
    BOOST_CHECK(riskId2 > 0);
    BOOST_CHECK(riskId1 != riskId2);

    // Test lookup
    BOOST_CHECK_EQUAL(config.getRiskName(riskId1), "IR/EUR-ESTR/1Y");
    BOOST_CHECK_EQUAL(config.getRiskName(riskId2), "IR/EUR-ESTR/2Y");
}

BOOST_AUTO_TEST_CASE(testOREConfigPricing) {
    BOOST_TEST_MESSAGE("Testing OREConfig with portfolio pricing...");

    // Clear stale global state from previous test suites
    IndexManager::instance().clearHistories();

    string inputPath = getTestDataPath();
    string example1Path = getExample1Path();
    boost::filesystem::path basePath(inputPath);
    boost::filesystem::path examplePath(example1Path);

    // Skip test if data files don't exist
    if (!boost::filesystem::exists(basePath / "conventions.xml") ||
        !boost::filesystem::exists(examplePath / "portfolio_swap.xml")) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    OREConfig config;

    // Set up configuration
    config.setAsOfDate("2016-02-05");
    config.setBaseCurrency("EUR");
    config.loadConventions((basePath / "conventions.xml").string());
    config.loadCurveConfig((basePath / "curveconfig.xml").string());
    config.loadMarketConfig((basePath / "todaysmarket.xml").string());
    config.loadPricingEngine((basePath / "pricingengine.xml").string());
    config.loadMarketData(
        (basePath / "market_20160205_flat.txt").string(),
        (basePath / "fixings_20160205.txt").string());

    // Initialize builders BEFORE building market (registers trade and engine builders)
    // May throw if already initialized by another test
    try {
        ore::analytics::initBuilders();
    } catch (const std::exception&) {
        // Already initialized
    }

    // Build the market
    config.build();
    BOOST_REQUIRE(config.isBuilt());
    BOOST_REQUIRE(config.engineFactory() != nullptr);

    // Load and build a portfolio
    auto portfolio = QuantLib::ext::make_shared<Portfolio>();
    portfolio->fromFile((examplePath / "portfolio_swap.xml").string());
    BOOST_TEST_MESSAGE("Loaded portfolio with " << portfolio->size() << " trades");

    // Build the portfolio with the engine factory (continueOnError=true to see what fails)
    portfolio->build(config.engineFactory(), "testOREConfigPricing", true);

    // Check how many trades were built
    size_t builtCount = 0;
    size_t failedCount = 0;
    for (const auto& [tradeId, trade] : portfolio->trades()) {
        if (trade->instrument()) {
            builtCount++;
        } else {
            failedCount++;
            BOOST_TEST_MESSAGE("Trade " << tradeId << " failed to build");
        }
    }
    BOOST_TEST_MESSAGE("Built " << builtCount << " trades, " << failedCount << " failed");

    // Price the successfully built trades
    for (const auto& [tradeId, trade] : portfolio->trades()) {
        if (trade->instrument()) {
            try {
                Real npv = trade->instrument()->NPV();
                BOOST_TEST_MESSAGE("Trade " << tradeId << ": NPV = " << npv << " " << trade->npvCurrency());
                // Just verify we get a valid number
                BOOST_CHECK(!std::isnan(npv));
            } catch (const std::exception& e) {
                BOOST_TEST_MESSAGE("Trade " << tradeId << " pricing failed: " << e.what());
            }
        }
    }

    // At least some trades should have been built
    BOOST_CHECK(builtCount > 0);
}

BOOST_AUTO_TEST_SUITE_END()
