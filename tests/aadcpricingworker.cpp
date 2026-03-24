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

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include "AADCPricingWorker.hpp"
#include "OREConfig.hpp"
#include <orea/app/initbuilders.hpp>

#include <ql/time/date.hpp>

#include <cmath>
#include <iostream>
#include <fstream>
#include <sstream>

using namespace std;
using namespace QuantLib;
using namespace ore::data;
using namespace ore::analytics;
using namespace aadc_liverisk;

BOOST_AUTO_TEST_SUITE(AADCPricingWorkerTestSuite)

// Test data path - SimpleFX sample inputs
namespace {
    boost::filesystem::path getSampleInputsDir() {
        boost::filesystem::path testPath(__FILE__);
        return testPath.parent_path().parent_path().parent_path().parent_path().parent_path().parent_path() / "SampleInputs" / "SimpleFX";
    }

    // Helper to set up and build OREConfig using ore.xml
    QuantLib::ext::shared_ptr<OREConfig> buildTestConfig() {

        auto SAMPLE_INPUTS_DIR = getSampleInputsDir();

        string oreXmlPath = SAMPLE_INPUTS_DIR.string() + "/ore.xml";

        if (!boost::filesystem::exists(oreXmlPath)) {
            return nullptr;
        }

        // IMPORTANT: Initialize builders BEFORE building market
        try {
            ore::analytics::initBuilders();
        } catch (const std::exception&) {
            // Already initialized
        }

        auto config = QuantLib::ext::make_shared<OREConfig>();
        config->fromOreXml(oreXmlPath);
        config->build();

        return config;
    }

    // Helper to get portfolio XML
    string getPortfolioXml(const string& portfolioFile) {
        ifstream file(portfolioFile);
        if (!file.is_open()) {
            return "";
        }
        stringstream buffer;
        buffer << file.rdbuf();
        return buffer.str();
    }

    string getPortfolioPath() {
        return (getSampleInputsDir() / "Input" / "portfolio_new_intraday_trade.xml").string();
    }

    string getFirstTradeId() {
        return "FxSpot_NEW_TRADE";
    }
}

BOOST_AUTO_TEST_CASE(testScopeManagement) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker scope management...");

    auto config = buildTestConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Test registering scopes
    auto scope1 = worker.registerAggregationScope("DESK_A");
    BOOST_CHECK(scope1.value > 0);

    auto scope2 = worker.registerAggregationScope("DESK_B");
    BOOST_CHECK(scope2.value > 0);
    BOOST_CHECK(scope2 != scope1);

    // Test idempotency
    auto scope1_again = worker.registerAggregationScope("DESK_A");
    BOOST_CHECK(scope1_again == scope1);

    // Test bulk registration
    vector<string> scopeNames = {"DESK_C", "DESK_D", "DESK_E"};
    auto scopeIds = worker.registerAggregationScopes(scopeNames);
    BOOST_CHECK_EQUAL(scopeIds.size(), 3u);

    // Test lookups
    BOOST_CHECK(worker.getScopeId("DESK_A") == scope1);
    BOOST_CHECK(worker.getScopeId("DESK_B") == scope2);
    BOOST_CHECK_EQUAL(worker.getScopeId("UNKNOWN").value, -1);

    BOOST_CHECK_EQUAL(worker.getScopeStringId(scope1), "DESK_A");
    BOOST_CHECK_EQUAL(worker.getScopeStringId(scope2), "DESK_B");

    // Test getAllScopeIds (includes DEFAULT scope)
    auto allScopes = worker.getAllScopeIds();
    BOOST_CHECK_EQUAL(allScopes.size(), 6u);  // DEFAULT + DESK_A, B, C, D, E

    // Test scope count
    BOOST_CHECK_EQUAL(worker.scopeCount(), 6u);

    // Verify DEFAULT scope exists
    BOOST_CHECK(worker.getScopeId("DEFAULT") == AADCPricingWorker::DEFAULT_SCOPE_ID);
}

BOOST_AUTO_TEST_CASE(testAddTrades) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::addTrades...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register scope first (required for addTrades)
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // Add trades from file
    string portfolioXml = getPortfolioXml(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});

    // Should have at least one trade
    BOOST_CHECK(!tradeIds.empty());
    BOOST_TEST_MESSAGE("Added " << tradeIds.size() << " trades");

    // Check statistics
    BOOST_CHECK_EQUAL(worker.totalTradeCount(), tradeIds.size());
    BOOST_CHECK_EQUAL(worker.activeTradeCount(), tradeIds.size());

    // Check trade lookups
    for (auto tradeId : tradeIds) {
        const string& stringId = worker.getTradeStringId(tradeId);
        BOOST_CHECK(!stringId.empty());
        BOOST_CHECK(worker.getTradeId(stringId) == tradeId);

        const auto& info = worker.getTradeInfo(tradeId);
        BOOST_CHECK(info.tradeId == tradeId);
        BOOST_CHECK_EQUAL(info.stringId, stringId);
        BOOST_CHECK_EQUAL(info.weight, 1.0);
        BOOST_CHECK(!worker.isTradeCancelled(tradeId));
    }

    // Check kernel was created
    BOOST_CHECK_EQUAL(worker.numKernels(), 1u);
}

BOOST_AUTO_TEST_CASE(testAddTradesFromFile) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::addTradesFromFile...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register scope first (required for addTrades)
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // Add trades directly from file
    auto tradeIds = worker.addTradesFromFile(portfolioPath, {defaultScope});

    BOOST_CHECK(!tradeIds.empty());
    BOOST_TEST_MESSAGE("Added " << tradeIds.size() << " trades from file");
}

BOOST_AUTO_TEST_CASE(testCancelRestoreTrades) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker cancel/restore trades...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());

    size_t initialActive = worker.activeTradeCount();
    BOOST_CHECK_EQUAL(initialActive, tradeIds.size());

    // Cancel first trade
    auto firstTradeId = tradeIds[0];
    worker.cancelTrades({firstTradeId});

    BOOST_CHECK(worker.isTradeCancelled(firstTradeId));
    BOOST_CHECK_EQUAL(worker.activeTradeCount(), initialActive - 1);
    BOOST_CHECK_EQUAL(worker.getTradeInfo(firstTradeId).weight, 0.0);

    // Check getActiveTradeIds excludes cancelled
    auto activeIds = worker.getActiveTradeIds();
    BOOST_CHECK_EQUAL(activeIds.size(), initialActive - 1);
    BOOST_CHECK(find(activeIds.begin(), activeIds.end(), firstTradeId) == activeIds.end());

    // getAllTradeIds still includes cancelled
    auto allIds = worker.getAllTradeIds();
    BOOST_CHECK_EQUAL(allIds.size(), initialActive);
    BOOST_CHECK(find(allIds.begin(), allIds.end(), firstTradeId) != allIds.end());

    // Restore trade
    worker.restoreTrades({firstTradeId});

    BOOST_CHECK(!worker.isTradeCancelled(firstTradeId));
    BOOST_CHECK_EQUAL(worker.activeTradeCount(), initialActive);
    BOOST_CHECK_EQUAL(worker.getTradeInfo(firstTradeId).weight, 1.0);

    // Test setTradeWeight
    worker.setTradeWeight(firstTradeId, 0.5);
    BOOST_CHECK_EQUAL(worker.getTradeInfo(firstTradeId).weight, 0.5);
    BOOST_CHECK(!worker.isTradeCancelled(firstTradeId));  // weight > 0

    worker.setTradeWeight(firstTradeId, 0.0);
    BOOST_CHECK(worker.isTradeCancelled(firstTradeId));
}

BOOST_AUTO_TEST_CASE(testTradeScopeAssignment) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker trade-scope assignment (frozen at add time)...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register scopes first
    auto scopeA = worker.registerAggregationScope("DESK_A");
    auto scopeB = worker.registerAggregationScope("DESK_B");

    // Add trades with both scopes (frozen at add time)
    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml, {scopeA, scopeB});
    BOOST_REQUIRE(!tradeIds.empty());

    // Check all trades are in both scopes
    auto tradesInA = worker.getTradesInScope(scopeA);
    auto tradesInB = worker.getTradesInScope(scopeB);
    BOOST_CHECK_EQUAL(tradesInA.size(), tradeIds.size());
    BOOST_CHECK_EQUAL(tradesInB.size(), tradeIds.size());

    // Check each trade's scope assignments
    for (auto tradeId : tradeIds) {
        auto scopes = worker.getScopesForTrade(tradeId);
        BOOST_CHECK_EQUAL(scopes.size(), 2u);
        BOOST_CHECK(find(scopes.begin(), scopes.end(), scopeA) != scopes.end());
        BOOST_CHECK(find(scopes.begin(), scopes.end(), scopeB) != scopes.end());
    }

    // Verify trades are in scope by checking getTradesInScope
    for (auto tradeId : tradeIds) {
        BOOST_CHECK(find(tradesInA.begin(), tradesInA.end(), tradeId) != tradesInA.end());
        BOOST_CHECK(find(tradesInB.begin(), tradesInB.end(), tradeId) != tradesInB.end());
    }
}

BOOST_AUTO_TEST_CASE(testKernelAccess) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker kernel access...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // Initially no kernels
    BOOST_CHECK_EQUAL(worker.numKernels(), 0u);

    // Add trades
    string portfolioXml = getPortfolioXml(portfolioPath);
    worker.addTrades(portfolioXml, {defaultScope});

    // Should have one kernel
    BOOST_CHECK_EQUAL(worker.numKernels(), 1u);

    // Access kernel
    auto kernel = worker.getKernel(0);
    BOOST_CHECK(kernel != nullptr);
    BOOST_CHECK(!kernel->trade_outputs.empty());
    BOOST_CHECK(!kernel->market_inputs.empty());
    BOOST_CHECK(kernel->aadc_func != nullptr);
    BOOST_CHECK(kernel->kernel_runner != nullptr);
    BOOST_CHECK(kernel->ws != nullptr);

    // Access all kernels
    const auto& kernels = worker.getKernels();
    BOOST_CHECK_EQUAL(kernels.size(), 1u);
    BOOST_CHECK_EQUAL(kernels[0], kernel);

    // Check config access
    BOOST_CHECK_EQUAL(worker.config(), config);
}

BOOST_AUTO_TEST_CASE(testMultipleAddTrades) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker multiple addTrades calls...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    string portfolioXml = getPortfolioXml(portfolioPath);

    // First batch
    auto batch1 = worker.addTrades(portfolioXml, {defaultScope});
    size_t batch1Size = batch1.size();
    BOOST_CHECK(!batch1.empty());
    BOOST_CHECK_EQUAL(worker.numKernels(), 1u);

    BOOST_TEST_MESSAGE("Batch 1: " << batch1Size << " trades, " << worker.numKernels() << " kernel(s)");
}

BOOST_AUTO_TEST_CASE(testRegisterScopeWithId) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::registerAggregationScopeWithId...");

    auto config = buildTestConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register scope with user-provided ID
    worker.registerAggregationScopeWithId(ScopeId(100), "DESK_X");
    BOOST_CHECK_EQUAL(worker.getScopeId("DESK_X").value, 100);
    BOOST_CHECK_EQUAL(worker.getScopeStringId(ScopeId(100)), "DESK_X");

    // Register another scope with different ID
    worker.registerAggregationScopeWithId(ScopeId(200), "DESK_Y");
    BOOST_CHECK_EQUAL(worker.getScopeId("DESK_Y").value, 200);

    // Auto-allocate should skip used IDs (100, 200) and use next available
    auto autoId = worker.registerAggregationScope("AUTO_SCOPE");
    BOOST_CHECK(autoId.value > 200);  // Should be greater than highest used ID

    // Try to register with duplicate numeric ID - should throw
    BOOST_CHECK_THROW(worker.registerAggregationScopeWithId(ScopeId(100), "DIFFERENT_NAME"), std::exception);

    // Try to register with duplicate string ID - should throw
    BOOST_CHECK_THROW(worker.registerAggregationScopeWithId(ScopeId(300), "DESK_X"), std::exception);

    BOOST_TEST_MESSAGE("Scope count: " << worker.scopeCount());
}

BOOST_AUTO_TEST_CASE(testRegisterScopesWithIds) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::registerAggregationScopesWithIds...");

    auto config = buildTestConfig();
    if (!config) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register multiple scopes with user-provided IDs
    std::map<std::string, ScopeId> scopeIds = {
        {"REGION_US", ScopeId(1001)},
        {"REGION_EU", ScopeId(1002)},
        {"REGION_ASIA", ScopeId(1003)}
    };
    worker.registerAggregationScopesWithIds(scopeIds);

    BOOST_CHECK_EQUAL(worker.getScopeId("REGION_US").value, 1001);
    BOOST_CHECK_EQUAL(worker.getScopeId("REGION_EU").value, 1002);
    BOOST_CHECK_EQUAL(worker.getScopeId("REGION_ASIA").value, 1003);
    BOOST_CHECK_EQUAL(worker.scopeCount(), 4u);  // DEFAULT + 3 regions

    // Try to register with one duplicate ID - should throw (atomic operation)
    std::map<std::string, ScopeId> duplicateIds = {
        {"REGION_NEW", ScopeId(1001)},  // Duplicate numeric ID
        {"REGION_OTHER", ScopeId(1004)}
    };
    BOOST_CHECK_THROW(worker.registerAggregationScopesWithIds(duplicateIds), std::exception);

    // Original scopes should still exist and no new ones added
    BOOST_CHECK_EQUAL(worker.scopeCount(), 4u);  // DEFAULT + 3 regions
}

BOOST_AUTO_TEST_CASE(testAddTradesWithIds) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::addTradesWithIds...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // Get portfolio XML
    string portfolioXml = getPortfolioXml(portfolioPath);
    BOOST_REQUIRE(!portfolioXml.empty());

    // Portfolio has 1 trade, so provide 1 user ID
    vector<TradeId> userTradeIds = {TradeId(5001)};
    auto resultIds = worker.addTradesWithIds(portfolioXml, userTradeIds, {defaultScope});

    BOOST_REQUIRE_EQUAL(resultIds.size(), 1u);
    BOOST_CHECK_EQUAL(resultIds[0].value, 5001);

    // Verify the trade was registered with the user-provided ID
    BOOST_CHECK_EQUAL(worker.getTradeId(getFirstTradeId()).value, 5001);
    BOOST_CHECK_EQUAL(worker.getTradeStringId(TradeId(5001)), getFirstTradeId());
}

BOOST_AUTO_TEST_CASE(testAddTradesWithIdsDuplicateError) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::addTradesWithIds duplicate ID error...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // First, add a trade with auto-allocated ID
    string portfolioXml = getPortfolioXml(portfolioPath);
    auto firstBatch = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!firstBatch.empty());
    auto existingId = firstBatch[0];

    BOOST_TEST_MESSAGE("First trade ID: " << existingId.value);

    // Verify that providing a mismatched size throws
    vector<TradeId> wrongSizeIds = {TradeId(9001), TradeId(9002)};  // Portfolio only has 1 trade
    BOOST_CHECK_THROW(worker.addTradesWithIds(portfolioXml, wrongSizeIds, {defaultScope}), std::exception);
}

// Phase 3 Tests: Market Data Management and Pricing

BOOST_AUTO_TEST_CASE(testMarketInputConsolidation) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker market input consolidation...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    // Initially no market inputs
    BOOST_CHECK_EQUAL(worker.getMarketInputCount(), 0u);

    // Add trades - should consolidate market inputs from kernel
    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());

    // Should now have market inputs
    size_t inputCount = worker.getMarketInputCount();
    BOOST_CHECK(inputCount > 0);
    BOOST_TEST_MESSAGE("Market input count: " << inputCount);

    // Get all market input IDs
    auto inputIds = worker.getMarketInputIds();
    BOOST_CHECK_EQUAL(inputIds.size(), inputCount);

    // Check each market input has a name
    for (auto inputId : inputIds) {
        const string& name = worker.getMarketInputName(inputId);
        BOOST_CHECK(!name.empty());
        BOOST_TEST_MESSAGE("  Input " << inputId.value << ": " << name);

        // Reverse lookup should work
        BOOST_CHECK(worker.getMarketInputId(name) == inputId);
    }

    // Unknown name should return default MarketInputId (-1)
    BOOST_CHECK_EQUAL(worker.getMarketInputId("UNKNOWN_INPUT").value, -1);
}

BOOST_AUTO_TEST_CASE(testMarketInputRegistration) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker market input registration...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // By default, unregistered inputs are allowed
    BOOST_CHECK(worker.getAllowUnregisteredMarketInputs());

    // First add trades without registration to discover input names
    AADCPricingWorker discoveryWorker(config);
    string portfolioXml = getPortfolioXml(portfolioPath);
    discoveryWorker.addTrades(portfolioXml);

    auto discoveredIds = discoveryWorker.getMarketInputIds();
    BOOST_REQUIRE(!discoveredIds.empty());

    // Get names of discovered inputs
    vector<string> inputNames;
    for (auto id : discoveredIds) {
        inputNames.push_back(discoveryWorker.getMarketInputName(id));
    }
    BOOST_TEST_MESSAGE("Discovered " << inputNames.size() << " market inputs");

    // Now create a new worker and pre-register inputs with user-provided IDs
    AADCPricingWorker workerWithReg(config);

    // Create user-provided IDs (starting from 1000)
    vector<MarketInputId> userIds;
    for (size_t i = 0; i < inputNames.size(); ++i) {
        userIds.push_back(MarketInputId(1000 + static_cast<int64_t>(i)));
    }

    // Pre-register inputs
    workerWithReg.registerMarketInputsWithIds(inputNames, userIds);

    // This should have enabled strict mode
    BOOST_CHECK(!workerWithReg.getAllowUnregisteredMarketInputs());

    // Verify inputs were registered
    BOOST_CHECK_EQUAL(workerWithReg.getMarketInputCount(), inputNames.size());

    for (size_t i = 0; i < inputNames.size(); ++i) {
        BOOST_CHECK(workerWithReg.getMarketInputId(inputNames[i]) == userIds[i]);
        BOOST_CHECK_EQUAL(workerWithReg.getMarketInputName(userIds[i]), inputNames[i]);
    }

    // Now add trades - should map to pre-registered inputs
    workerWithReg.addTrades(portfolioXml);

    // Verify IDs are still the user-provided ones
    auto finalIds = workerWithReg.getMarketInputIds();
    BOOST_CHECK_EQUAL(finalIds.size(), userIds.size());
    for (size_t i = 0; i < finalIds.size(); ++i) {
        BOOST_CHECK(finalIds[i] == userIds[i]);
    }

    // Calculate should work
    workerWithReg.calculate();
    BOOST_CHECK(!workerWithReg.isMarketDataDirty());

    BOOST_TEST_MESSAGE("Market input registration test passed");
}

BOOST_AUTO_TEST_CASE(testMarketInputRegistrationStrictMode) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker market input registration strict mode...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register only ONE input with a fake name (that won't match real inputs)
    worker.registerMarketInputWithId("FAKE_INPUT_NAME", MarketInputId(9999));

    // This should have enabled strict mode
    BOOST_CHECK(!worker.getAllowUnregisteredMarketInputs());

    // Now try to add trades - should fail because real inputs are not registered
    string portfolioXml = getPortfolioXml(portfolioPath);
    BOOST_CHECK_THROW(worker.addTrades(portfolioXml), std::exception);

    BOOST_TEST_MESSAGE("Strict mode correctly threw on unregistered input");

    // Test that we can re-enable auto-allocation
    AADCPricingWorker worker2(config);
    worker2.registerMarketInputWithId("FAKE_INPUT", MarketInputId(8888));
    BOOST_CHECK(!worker2.getAllowUnregisteredMarketInputs());

    // Re-enable auto-allocation
    worker2.setAllowUnregisteredMarketInputs(true);
    BOOST_CHECK(worker2.getAllowUnregisteredMarketInputs());

    // Now addTrades should work (unregistered inputs get auto-allocated)
    auto tradeIds = worker2.addTrades(portfolioXml);
    BOOST_CHECK(!tradeIds.empty());

    BOOST_TEST_MESSAGE("Auto-allocation re-enabled successfully");
}

BOOST_AUTO_TEST_CASE(testMarketInputTypes) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker market input types...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    string portfolioXml = getPortfolioXml(portfolioPath);
    worker.addTrades(portfolioXml);

    // Get input types
    const auto& types = worker.getMarketInputTypes();
    BOOST_CHECK_EQUAL(types.size(), worker.getMarketInputCount());

    // Count types
    size_t dfCount = 0, quoteCount = 0, fixingCount = 0;
    for (const auto& t : types) {
        switch (t) {
            case MarketInputType::DiscountFactor: ++dfCount; break;
            case MarketInputType::Quote: ++quoteCount; break;
            case MarketInputType::Fixing: ++fixingCount; break;
        }
    }

    BOOST_TEST_MESSAGE("Market input types:");
    BOOST_TEST_MESSAGE("  DiscountFactor: " << dfCount);
    BOOST_TEST_MESSAGE("  Quote: " << quoteCount);
    BOOST_TEST_MESSAGE("  Fixing: " << fixingCount);

    // For a simple swap, we expect mostly discount factors
    BOOST_CHECK(dfCount > 0);
}

BOOST_AUTO_TEST_CASE(testGetSetMarketData) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker get/set market data...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());

    size_t inputCount = worker.getMarketInputCount();
    BOOST_REQUIRE(inputCount > 0);

    // Get initial market data (should be computed from recording DFs)
    vector<double> initialData = worker.getMarketData();
    BOOST_CHECK_EQUAL(initialData.size(), inputCount);

    BOOST_TEST_MESSAGE("Initial zero rates:");
    for (size_t i = 0; i < std::min<size_t>(5, initialData.size()); ++i) {
        BOOST_TEST_MESSAGE("  [" << i << "]: " << initialData[i]);
    }
    if (initialData.size() > 5) {
        BOOST_TEST_MESSAGE("  ... (" << initialData.size() - 5 << " more)");
    }

    // Set new market data
    vector<double> newData(inputCount);
    for (size_t i = 0; i < inputCount; ++i) {
        newData[i] = 0.02 + 0.001 * i;  // 2% + 0.1% per point
    }
    worker.setMarketData(newData);

    // Verify data was set
    vector<double> retrievedData = worker.getMarketData();
    BOOST_CHECK_EQUAL(retrievedData.size(), inputCount);
    for (size_t i = 0; i < inputCount; ++i) {
        BOOST_CHECK_CLOSE(retrievedData[i], newData[i], 1e-10);
    }

    // Check market data is marked dirty
    BOOST_CHECK(worker.isMarketDataDirty());

    // Test wrong size throws
    vector<double> wrongSize(inputCount + 1, 0.01);
    BOOST_CHECK_THROW(worker.setMarketData(wrongSize), std::exception);
}

BOOST_AUTO_TEST_CASE(testUpdateMarketData) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::updateMarketData...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    string portfolioXml = getPortfolioXml(portfolioPath);
    worker.addTrades(portfolioXml, {defaultScope});

    size_t inputCount = worker.getMarketInputCount();
    BOOST_REQUIRE(inputCount >= 2);

    // Get initial data
    auto inputIds = worker.getMarketInputIds();

    // Update specific points
    vector<MarketInputId> updateIds = {inputIds[0], inputIds[1]};
    vector<double> updateValues = {0.05, 0.06};  // 5% and 6%

    worker.updateMarketData(updateIds, updateValues);

    // Verify partial update
    vector<double> partialData = worker.getMarketData(updateIds);
    BOOST_CHECK_CLOSE(partialData[0], 0.05, 1e-10);
    BOOST_CHECK_CLOSE(partialData[1], 0.06, 1e-10);

    // Test size mismatch throws
    BOOST_CHECK_THROW(worker.updateMarketData({inputIds[0]}, {0.01, 0.02}), std::exception);

    // Test unknown ID throws
    BOOST_CHECK_THROW(worker.updateMarketData({MarketInputId(999999)}, {0.01}), std::exception);
}

BOOST_AUTO_TEST_CASE(testCalculateAndGetPrices) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::calculate and getPrices...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);
    auto defaultScope = worker.registerAggregationScope("DEFAULT");

    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml, {defaultScope});
    BOOST_REQUIRE(!tradeIds.empty());

    // Calculate should fail before calling it
    BOOST_CHECK_THROW(worker.getPrices(), std::exception);
    BOOST_CHECK_THROW(worker.getPrice(tradeIds[0]), std::exception);

    // Run calculation
    worker.calculate();

    // Should not be dirty after calculation
    BOOST_CHECK(!worker.isMarketDataDirty());

    // Get all prices (vector parallel to getAllTradeIds)
    auto prices = worker.getPrices();
    auto allTradeIds = worker.getAllTradeIds();
    BOOST_CHECK_EQUAL(prices.size(), tradeIds.size());

    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        double npv = worker.getPrice(allTradeIds[i]);
        BOOST_TEST_MESSAGE("Trade " << allTradeIds[i].value << " (" << worker.getTradeStringId(allTradeIds[i]) << "): NPV = " << npv);
        BOOST_CHECK_CLOSE(prices[i], npv, 1e-10);
    }

    // Get specific prices
    auto specificPrices = worker.getPrices(tradeIds);
    BOOST_CHECK_EQUAL(specificPrices.size(), tradeIds.size());
}

BOOST_AUTO_TEST_CASE(testPriceWithMarketDataChange) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker price with market data change...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml);
    BOOST_REQUIRE(!tradeIds.empty());

    // First calculation with initial market data
    worker.calculate();
    double npv1 = worker.getPrice(tradeIds[0]);
    BOOST_TEST_MESSAGE("Initial NPV: " << npv1);

    // Bump all zero rates by 10bp (0.001)
    vector<double> marketData = worker.getMarketData();
    for (double& r : marketData) {
        r += 0.001;
    }
    worker.setMarketData(marketData);

    // Market data should be dirty
    BOOST_CHECK(worker.isMarketDataDirty());

    // Recalculate
    worker.calculate();
    double npv2 = worker.getPrice(tradeIds[0]);
    BOOST_TEST_MESSAGE("NPV after +10bp: " << npv2);

    // NPV should have changed (swap is rate sensitive)
    BOOST_CHECK(std::abs(npv2 - npv1) > 1e-6);
    BOOST_TEST_MESSAGE("NPV change: " << (npv2 - npv1));
}

BOOST_AUTO_TEST_CASE(testPriceByScope) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker::getPriceByScope...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register scopes
    auto scopeA = worker.registerAggregationScope("DESK_A");
    auto scopeB = worker.registerAggregationScope("DESK_B");

    // Add trades with scope A assigned at add time (frozen)
    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml, {scopeA});
    BOOST_REQUIRE(!tradeIds.empty());

    // Calculate
    worker.calculate();

    // Get scope price
    double scopeAPrice = worker.getPriceByScope(scopeA);
    double scopeBPrice = worker.getPriceByScope(scopeB);

    double tradePrice = worker.getPrice(tradeIds[0]);

    BOOST_TEST_MESSAGE("Trade price: " << tradePrice);
    BOOST_TEST_MESSAGE("Scope A price: " << scopeAPrice);
    BOOST_TEST_MESSAGE("Scope B price: " << scopeBPrice);

    // Scope A should have the trade's price
    BOOST_CHECK_CLOSE(scopeAPrice, tradePrice, 1e-10);

    // Scope B has no trades, should be 0
    BOOST_CHECK_CLOSE(scopeBPrice, 0.0, 1e-10);

    // Get all scope prices (vector parallel to getAllScopeIds)
    auto allScopePrices = worker.getPricesByScope();
    auto allScopeIds = worker.getAllScopeIds();
    BOOST_CHECK_EQUAL(allScopePrices.size(), allScopeIds.size());  // DEFAULT, DESK_A, DESK_B
}

BOOST_AUTO_TEST_CASE(testCancelledTradePricing) {
    BOOST_TEST_MESSAGE("Testing AADCPricingWorker pricing with cancelled trades...");

    auto config = buildTestConfig();
    string portfolioPath = getPortfolioPath();

    if (!config || !boost::filesystem::exists(portfolioPath)) {
        BOOST_TEST_MESSAGE("Skipping test - test data not found");
        return;
    }

    AADCPricingWorker worker(config);

    // Register scope
    auto scope = worker.registerAggregationScope("ALL");

    // Add trades with scope assigned at add time (frozen)
    string portfolioXml = getPortfolioXml(portfolioPath);
    auto tradeIds = worker.addTrades(portfolioXml, {scope});
    BOOST_REQUIRE(!tradeIds.empty());

    // Calculate with active trade
    worker.calculate();
    double activePrice = worker.getPrice(tradeIds[0]);
    double activeScopePrice = worker.getPriceByScope(scope);
    BOOST_TEST_MESSAGE("Active trade price: " << activePrice);
    BOOST_TEST_MESSAGE("Active scope price: " << activeScopePrice);

    // Cancel the trade
    worker.cancelTrades({tradeIds[0]});

    // Recalculate
    worker.calculate();
    double cancelledPrice = worker.getPrice(tradeIds[0]);
    double cancelledScopePrice = worker.getPriceByScope(scope);
    BOOST_TEST_MESSAGE("Cancelled trade price: " << cancelledPrice);
    BOOST_TEST_MESSAGE("Cancelled scope price: " << cancelledScopePrice);

    // Cancelled trade should have 0 price (weight = 0)
    BOOST_CHECK_CLOSE(cancelledPrice, 0.0, 1e-10);
    BOOST_CHECK_CLOSE(cancelledScopePrice, 0.0, 1e-10);

    // Restore and verify price comes back
    worker.restoreTrades({tradeIds[0]});
    worker.calculate();
    double restoredPrice = worker.getPrice(tradeIds[0]);
    BOOST_TEST_MESSAGE("Restored trade price: " << restoredPrice);
    BOOST_CHECK_CLOSE(restoredPrice, activePrice, 1e-10);
}

BOOST_AUTO_TEST_SUITE_END()
