#pragma once

/*! \file OREParConverter.hpp
    \brief Par sensitivity converter — computes Jacobian from ORE config and converts
           zero-rate sensitivities to par-rate sensitivities.

    Usage:
        OREParConverter converter(config);
        converter.build(market);
        auto parSensi = converter.convert(zeroSensi);  // map<string, double>
*/

#include "OREConfig.hpp"

#include <orea/engine/parsensitivityanalysis.hpp>
#include <orea/engine/parsensitivityinstrumentbuilder.hpp>
#include <orea/scenario/scenariosimmarket.hpp>
#include <orea/scenario/sensitivityscenariogenerator.hpp>
#include <orea/scenario/deltascenariofactory.hpp>

#include <ql/shared_ptr.hpp>

#include <map>
#include <string>
#include <vector>

namespace aadc_liverisk {

using ore::analytics::OREConfig;

//! Par sensitivity converter using ORE's Jacobian computation.
//!
//! Builds the zero→par Jacobian from ORE market config and sensitivity
//! parameters, then converts AADC zero-rate adjoints to par-rate deltas.
//!
//! Thread safety: not thread-safe. Build once, convert many times.
class OREParConverter {
public:
    //! Construct from OREConfig (must have sensitivityConfig + simMarketParams loaded)
    explicit OREParConverter(QuantLib::ext::shared_ptr<OREConfig> config);

    //! Build the Jacobian matrix.
    //! Requires market to be built (config->build() called).
    //! This creates par instruments, runs scenario analysis, and inverts the matrix.
    void build();

    //! Check if the Jacobian has been built
    bool isBuilt() const { return converter_ != nullptr; }

    //! Convert zero-rate sensitivities to par-rate sensitivities.
    //! Input:  map of simKey (e.g. "DiscountCurve/USD/3/1Y") → zero delta
    //! Output: map of simKey → par delta
    std::map<std::string, double> convert(const std::map<std::string, double>& zeroSensi) const;

    //! Convert a vector of zero-rate sensitivities (ordered by rawKeys) to par deltas.
    //! Returns vector ordered by parKeys.
    std::vector<double> convertVector(const std::vector<double>& zeroSensi) const;

    //! Get the ordered list of raw (zero) risk factor keys
    const std::vector<ore::analytics::RiskFactorKey>& rawKeys() const;

    //! Get the ordered list of par risk factor keys
    const std::vector<ore::analytics::RiskFactorKey>& parKeys() const;

    //! Get the raw key as a string by index
    std::string rawKeyString(size_t index) const;

    //! Get the par key as a string by index
    std::string parKeyString(size_t index) const;

    //! Number of risk factors in the Jacobian
    size_t size() const;

private:
    QuantLib::ext::shared_ptr<OREConfig> config_;
    QuantLib::ext::shared_ptr<ore::analytics::ParSensitivityAnalysis> parAnalysis_;
    QuantLib::ext::shared_ptr<ore::analytics::ParSensitivityConverter> converter_;
    std::vector<ore::analytics::RiskFactorKey> rawKeysVec_;
    std::vector<ore::analytics::RiskFactorKey> parKeysVec_;
    std::map<std::string, size_t> rawKeyIndex_;  // string key → index for fast lookup
};

} // namespace aadc_liverisk
