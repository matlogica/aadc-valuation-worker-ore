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

/*! \file orea/aadc/AADCPricingWorker.hpp
    \brief AADCPricingWorker - Main worker for AADC Live Risk pricing
*/

#pragma once

#include <orea/aadc/core/AADCPricingWorkerT.hpp>
#include <orea/aadc/AADCT0Kernel.hpp>
#include <orea/aadc/OREConfig.hpp>
#include <orea/aadc/OREPortfolioParser.hpp>
#include <orea/aadc/OREKernelRecorder.hpp>

namespace ore {
namespace analytics {

//! AADC Pricing Worker for Live Risk calculations
/*!
 * AADCPricingWorker manages the lifecycle of AADC kernels for pricing trades
 * and computing sensitivities. It maintains registries for trades and aggregation
 * scopes, and handles kernel recording and evaluation.
 *
 * This is a typedef of the template class AADCPricingWorkerT instantiated with
 * ORE-specific types. The template enables testing with mock implementations.
 *
 * A DEFAULT scope is automatically created and can be used when no specific
 * scope is needed. Access it via DEFAULT_SCOPE_ID or by passing an empty
 * scopeIds vector to addTrades.
 *
 * Usage:
 * \code
 * // Create and configure OREConfig
 * auto config = QuantLib::ext::make_shared<OREConfig>();
 * config->setAsOfDate("2024-01-15");
 * config->loadConventions("conventions.xml");
 * // ... load other configs ...
 * config->build();
 *
 * // Create worker
 * AADCPricingWorker worker(config);
 *
 * // Add trades to DEFAULT scope (simplest usage)
 * std::string portfolioXml = R"(<Portfolio>...</Portfolio>)";
 * auto tradeIds = worker.addTrades(portfolioXml);
 *
 * // Or register custom scopes and assign at add time
 * int64_t deskA = worker.registerAggregationScope("DESK_A");
 * int64_t deskB = worker.registerAggregationScope("DESK_B");
 * auto moreIds = worker.addTrades(moreTradesXml, {deskA, deskB});
 *
 * // Later: cancel trades
 * worker.cancelTrades({tradeIds[0]});
 * \endcode
 */
using AADCPricingWorker = aadc_liverisk::AADCPricingWorkerT<
    OREConfig,
    OREPortfolioParser,
    OREKernelRecorder,
    AADCT0LiveRiskKernel
>;

} // namespace analytics
} // namespace ore
