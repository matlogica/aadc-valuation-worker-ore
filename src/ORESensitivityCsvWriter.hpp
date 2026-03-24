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

/*! \file ORESensitivityCsvWriter.hpp
    \brief Write AADC sensitivity results in ORE-compatible CSV format
*/

#pragma once

#include "AADCScenarioSimMarket.hpp"
#include <orea/scenario/sensitivityscenariodata.hpp>
#include <ql/time/date.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>

#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace ore {
namespace analytics {

//! Extract base market values (Vol, FX) from AADCScenarioSimMarket's absoluteSimData.
//! These are the actual vol/FX values used as base for relative shifts.
//! Returns simKey → baseValue map.
inline std::map<std::string, double> buildBaseValues(
    const QuantLib::ext::shared_ptr<AADCScenarioSimMarket>& simMarket) {

    std::map<std::string, double> result;
    for (const auto& [key, val] : simMarket->absoluteSimData()) {
        if (key.keytype == RiskFactorKey::KeyType::SwaptionVolatility ||
            key.keytype == RiskFactorKey::KeyType::FXSpot) {
            std::ostringstream oss;
            oss << key;
            result[oss.str()] = AAD_PASSIVE(val);
        }
    }
    return result;
}

//! Per-factor metadata derived from SensitivityScenarioData
struct FactorInfo {
    std::string factorString;  //!< ORE factor string, e.g. "DiscountCurve/EUR/5/7Y"
    double shiftSize;          //!< Actual shift size (= configShiftSize * baseValue for relative)
    double configShiftSize;    //!< Raw config shift size (e.g., 0.001 for vol, 0.01 for FX)
    double shiftTime;          //!< Year fraction for IR/Index pillar (0.0 for Vol/FX)
    bool isRelative = false;   //!< True if shift type is Relative
    enum Type { IR, Index, Vol, FX, Unknown } type = Unknown;
};

//! Build factor info map from SensitivityScenarioData.
//! Returns: simKey (e.g. "DiscountCurve/EUR/5") → FactorInfo.
//! Works with any market configuration — all names/tenors come from sensiData.
//!
//! \param baseValues  Optional map of simKey → base market value (vol, FX spot).
//!   For relative-shift factors (Vol, FX), the actual shift = configShiftSize × baseValue.
//!   If not provided, shiftSize is stored as configShiftSize (only correct for absolute shifts).
inline std::map<std::string, FactorInfo> buildFactorInfo(
    const QuantLib::ext::shared_ptr<SensitivityScenarioData>& sensiData,
    const QuantLib::DayCounter& dc,
    const QuantLib::Date& asof,
    const std::map<std::string, double>& baseValues = {}) {

    std::map<std::string, FactorInfo> result;

    auto applyBaseValue = [&](FactorInfo& info, const std::string& simKey) {
        info.configShiftSize = info.shiftSize;
        if (info.isRelative) {
            auto it = baseValues.find(simKey);
            if (it != baseValues.end())
                info.shiftSize *= it->second;
        }
    };

    // DiscountCurve
    for (const auto& [ccy, shiftData] : sensiData->discountCurveShiftData()) {
        for (QuantLib::Size j = 0; j < shiftData->shiftTenors.size(); ++j) {
            std::string simKey = "DiscountCurve/" + ccy + "/" + std::to_string(j);
            std::ostringstream tenorStr;
            tenorStr << shiftData->shiftTenors[j];
            FactorInfo info;
            info.factorString = simKey + "/" + tenorStr.str();
            info.shiftSize = AAD_PASSIVE(shiftData->shiftSize);
            info.shiftTime = AAD_PASSIVE(dc.yearFraction(asof, asof + shiftData->shiftTenors[j]));
            info.isRelative = (shiftData->shiftType == ShiftType::Relative);
            info.type = FactorInfo::IR;
            applyBaseValue(info, simKey);
            result[simKey] = info;
        }
    }

    // IndexCurve
    for (const auto& [name, shiftData] : sensiData->indexCurveShiftData()) {
        for (QuantLib::Size j = 0; j < shiftData->shiftTenors.size(); ++j) {
            std::string simKey = "IndexCurve/" + name + "/" + std::to_string(j);
            std::ostringstream tenorStr;
            tenorStr << shiftData->shiftTenors[j];
            FactorInfo info;
            info.factorString = simKey + "/" + tenorStr.str();
            info.shiftSize = AAD_PASSIVE(shiftData->shiftSize);
            info.shiftTime = AAD_PASSIVE(dc.yearFraction(asof, asof + shiftData->shiftTenors[j]));
            info.isRelative = (shiftData->shiftType == ShiftType::Relative);
            info.type = FactorInfo::Index;
            applyBaseValue(info, simKey);
            result[simKey] = info;
        }
    }

    // SwaptionVolatility
    for (const auto& [qualifier, volData] : sensiData->swaptionVolShiftData()) {
        QuantLib::Size nExpiry = volData->shiftExpiries.size();
        QuantLib::Size nTerm = volData->shiftTerms.size();
        QuantLib::Size nStrike = volData->shiftStrikes.size();
        if (nStrike == 0) nStrike = 1;

        for (QuantLib::Size j = 0; j < nExpiry; ++j) {
            for (QuantLib::Size k = 0; k < nTerm; ++k) {
                for (QuantLib::Size l = 0; l < nStrike; ++l) {
                    QuantLib::Size idx = j * nTerm * nStrike + k * nStrike + l;
                    std::string simKey = "SwaptionVolatility/" + qualifier + "/" + std::to_string(idx);

                    std::ostringstream desc;
                    desc << volData->shiftExpiries[j] << "/" << volData->shiftTerms[k] << "/";
                    if (volData->shiftStrikes.empty() ||
                        AAD_PASSIVE(std::abs(volData->shiftStrikes[l])) < 1e-12) {
                        desc << "ATM";
                    } else {
                        desc << std::setprecision(4) << AAD_PASSIVE(volData->shiftStrikes[l]);
                    }

                    FactorInfo info;
                    info.factorString = simKey + "/" + desc.str();
                    info.shiftSize = AAD_PASSIVE(volData->shiftSize);
                    info.shiftTime = 0.0;
                    info.isRelative = (volData->shiftType == ShiftType::Relative);
                    info.type = FactorInfo::Vol;
                    applyBaseValue(info, simKey);
                    result[simKey] = info;
                }
            }
        }
    }

    // FXSpot
    for (const auto& [pair, fxData] : sensiData->fxShiftData()) {
        std::string simKey = "FXSpot/" + pair + "/0";
        FactorInfo info;
        info.factorString = simKey + "/spot";
        info.shiftSize = AAD_PASSIVE(fxData->shiftSize);
        info.shiftTime = 0.0;
        info.isRelative = (fxData->shiftType == ShiftType::Relative);
        info.type = FactorInfo::FX;
        applyBaseValue(info, simKey);
        result[simKey] = info;
    }

    return result;
}

//! Compute ORE-equivalent delta from AADC adjoint (dNPV/dSpread).
//! Assumes UseSpreadedTermStructures=true.
//!
//! IR/Index: delta = adjoint × (exp(-h×t) - 1)
//! Vol (relative): delta = adjoint × shiftSize  (shiftSize = configShift × baseVol)
//! FX (relative): delta = adjoint × configShiftSize  (adjoint already includes baseFX via chain rule)
inline double computeDelta(double adjoint, const FactorInfo& info) {
    switch (info.type) {
        case FactorInfo::IR:
        case FactorInfo::Index:
            return adjoint * (std::exp(-info.configShiftSize * info.shiftTime) - 1.0);
        case FactorInfo::Vol:
            return adjoint * info.shiftSize;
        case FactorInfo::FX:
            return adjoint * info.configShiftSize;
        default:
            return 0.0;
    }
}

//! Write sensitivity CSV in ORE format.
//!
//! \param path        Output file path
//! \param tradeIds    Trade string IDs (ordered)
//! \param baseNpvs    Base NPV per trade (same order as tradeIds)
//! \param adjoints    Per-trade adjoint map: tradeId → (simKey → adjoint)
//! \param factorInfo  Factor metadata from buildFactorInfo()
//! \param baseCurrency Base currency string (e.g. "USD")
//! \param isPar       If true, writes IsPar=true (for par sensitivity output)
//! \param precision   Output precision for numeric values
inline void writeSensitivityCsv(
    const std::string& path,
    const std::vector<std::string>& tradeIds,
    const std::vector<double>& baseNpvs,
    const std::map<std::string, std::map<std::string, double>>& adjoints,
    const std::map<std::string, FactorInfo>& factorInfo,
    const std::string& baseCurrency,
    bool isPar = false,
    int precision = 8) {

    std::ofstream file(path);
    QL_REQUIRE(file.is_open(), "writeSensitivityCsv: cannot open " << path);

    file << "#TradeId,IsPar,Factor_1,ShiftSize_1,Factor_2,ShiftSize_2,"
         << "Currency,Base NPV,Delta,Gamma" << std::endl;

    std::string isParStr = isPar ? "true" : "false";

    for (size_t i = 0; i < tradeIds.size(); ++i) {
        const std::string& tid = tradeIds[i];
        double npv = baseNpvs[i];

        auto adjIt = adjoints.find(tid);
        if (adjIt == adjoints.end()) continue;

        for (const auto& [simKey, adjoint] : adjIt->second) {
            if (std::abs(adjoint) < 1e-15) continue;

            auto fiIt = factorInfo.find(simKey);
            if (fiIt == factorInfo.end()) continue;

            const auto& fi = fiIt->second;
            double delta = isPar ? adjoint : computeDelta(adjoint, fi);

            if (std::abs(delta) < 1e-15) continue;

            file << tid << ","
                 << isParStr << ","
                 << fi.factorString << ","
                 << std::fixed << std::setprecision(precision) << fi.shiftSize << ","
                 << ","  // Factor_2 empty
                 << std::setprecision(precision) << 0.0 << ","
                 << baseCurrency << ","
                 << std::setprecision(precision) << npv << ","
                 << std::setprecision(precision) << delta << ","
                 << std::endl;
        }
    }
}

//! Write NPV CSV in ORE format.
//!
//! \param path        Output file path
//! \param tradeIds    Trade string IDs (ordered)
//! \param npvs        NPV in base currency per trade (same order as tradeIds)
//! \param baseCurrency Base currency string (e.g. "USD")
//! \param precision   Output precision for numeric values
inline void writeNpvCsv(
    const std::string& path,
    const std::vector<std::string>& tradeIds,
    const std::vector<double>& npvs,
    const std::string& baseCurrency,
    int precision = 6) {

    std::ofstream file(path);
    QL_REQUIRE(file.is_open(), "writeNpvCsv: cannot open " << path);

    file << "#TradeId,TradeType,Maturity,MaturityTime,NPV,NpvCurrency,"
         << "NPV(Base),BaseCurrency,Notional,NotionalCurrency,"
         << "Notional(Base),NettingSet,CounterParty" << std::endl;

    for (size_t i = 0; i < tradeIds.size(); ++i) {
        file << tradeIds[i] << ","     // TradeId
             << ","                     // TradeType
             << ","                     // Maturity
             << ","                     // MaturityTime
             << ","                     // NPV (native ccy)
             << ","                     // NpvCurrency
             << std::fixed << std::setprecision(precision) << npvs[i] << ","  // NPV(Base)
             << baseCurrency << ","     // BaseCurrency
             << ","                     // Notional
             << ","                     // NotionalCurrency
             << ","                     // Notional(Base)
             << ","                     // NettingSet
             << std::endl;             // CounterParty (empty)
    }
}

//! Convenience: extract per-trade adjoints from AADCPricingWorker.
//! Returns tradeId → (simKey → adjoint) map.
template <typename WorkerT>
std::map<std::string, std::map<std::string, double>>
extractTradeAdjoints(WorkerT& worker) {
    std::map<std::string, std::map<std::string, double>> result;
    auto allTradeIds = worker.getAllTradeIds();
    for (auto tid : allTradeIds) {
        std::string tradeStr = worker.getTradeStringId(tid);
        auto sensiIds = worker.getSensitivityIdsForTrade(tid);
        auto sensiVals = worker.getTradeSensitivityValues(tid);
        auto& tradeMap = result[tradeStr];
        for (size_t i = 0; i < sensiIds.size(); ++i) {
            if (std::abs(sensiVals[i]) < 1e-15) continue;
            tradeMap[worker.getSensitivityName(sensiIds[i])] = sensiVals[i];
        }
    }
    return result;
}

//! Convenience: extract trade IDs and NPVs in consistent order from worker.
template <typename WorkerT>
std::pair<std::vector<std::string>, std::vector<double>>
extractTradeNpvs(WorkerT& worker) {
    auto allTradeIds = worker.getAllTradeIds();
    auto prices = worker.getPrices();
    std::vector<std::string> tradeStrs;
    std::vector<double> npvs;
    tradeStrs.reserve(allTradeIds.size());
    npvs.reserve(allTradeIds.size());
    for (size_t i = 0; i < allTradeIds.size(); ++i) {
        tradeStrs.push_back(worker.getTradeStringId(allTradeIds[i]));
        npvs.push_back(AAD_PASSIVE(prices[i]));
    }
    return {tradeStrs, npvs};
}

} // namespace analytics
} // namespace ore
