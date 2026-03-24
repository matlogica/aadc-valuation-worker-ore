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

#include <orea/aadc/AADCPricingWorker.hpp>

// ═══════════════════════════════════════════════════════════════════════════
// AADCT0LiveRiskKernel method implementations (for template compatibility)
// ═══════════════════════════════════════════════════════════════════════════

void AADCT0LiveRiskKernel::setInputValue(size_t index, double value) {
    if (index < market_inputs.size()) {
        ws->valp(market_inputs[index].second)[0] = value;
    }
}

std::vector<double> AADCT0LiveRiskKernel::runForward() const {
    kernel_runner->forward();
    std::vector<double> results;
    results.reserve(trade_outputs.size());
    for (size_t i = 0; i < trade_outputs.size(); ++i) {
        double npv = ws->valp(trade_outputs[i].second)[0];
        double weight = (i < trade_weights.size()) ? trade_weights[i] : 1.0;
        results.push_back(npv * weight);
    }
    return results;
}
