/*
 * AADC Live Risk ORE Portfolio Parser - Implementation
 */

#include "OREPortfolioParser.hpp"
#include "OREConfig.hpp"

#include <ored/utilities/xmlutils.hpp>

#include <ql/errors.hpp>

#include <fstream>
#include <sstream>

namespace ore::analytics {

// ═══════════════════════════════════════════════════════════════════════════
// Constructor
// ═══════════════════════════════════════════════════════════════════════════

OREPortfolioParser::OREPortfolioParser(const QuantLib::ext::shared_ptr<OREConfig>& config)
    : config_(config) {
    QL_REQUIRE(config_, "OREPortfolioParser: config cannot be null");
}

// ═══════════════════════════════════════════════════════════════════════════
// Parsing
// ═══════════════════════════════════════════════════════════════════════════

void OREPortfolioParser::parse(const std::string& xml) {
    // Create new portfolio
    portfolio_ = QuantLib::ext::make_shared<ore::data::Portfolio>();
    built_ = false;

    // Parse from XML string
    portfolio_->fromXMLString(xml);
}

void OREPortfolioParser::parseFromFile(const std::string& filePath) {
    // Read file contents
    std::ifstream file(filePath);
    QL_REQUIRE(file.is_open(), "OREPortfolioParser: cannot open file '" << filePath << "'");

    std::stringstream buffer;
    buffer << file.rdbuf();

    // Parse the contents
    parse(buffer.str());
}

void OREPortfolioParser::clear() {
    portfolio_.reset();
    built_ = false;
}

// ═══════════════════════════════════════════════════════════════════════════
// Building
// ═══════════════════════════════════════════════════════════════════════════

void OREPortfolioParser::build(const std::string& context) {
    QL_REQUIRE(portfolio_, "OREPortfolioParser::build: no portfolio parsed");
    QL_REQUIRE(config_->isBuilt(), "OREPortfolioParser::build: OREConfig must be built first");

    // Build portfolio with engine factory
    portfolio_->build(config_->engineFactory(), context, true);

    built_ = true;
}

void OREPortfolioParser::buildWithFactory(
    const QuantLib::ext::shared_ptr<EngineFactory>& factory,
    const std::string& context) {
    QL_REQUIRE(portfolio_, context + ": no portfolio parsed");
    QL_REQUIRE(factory, context + ": engine factory cannot be null");

    portfolio_->build(factory, context, true);
    built_ = true;
}

// ═══════════════════════════════════════════════════════════════════════════
// Trade Access
// ═══════════════════════════════════════════════════════════════════════════

const OREPortfolioParser::TradeMap& OREPortfolioParser::trades() const {
    QL_REQUIRE(portfolio_, "OREPortfolioParser::trades: no portfolio parsed");
    return portfolio_->trades();
}

QuantLib::ext::shared_ptr<ore::data::Trade> OREPortfolioParser::getTrade(const std::string& tradeId) const {
    if (!portfolio_) {
        return nullptr;
    }

    const auto& tradeMap = portfolio_->trades();
    auto it = tradeMap.find(tradeId);
    if (it != tradeMap.end()) {
        return it->second;
    }
    return nullptr;
}

std::vector<std::string> OREPortfolioParser::getTradeIds() const {
    std::vector<std::string> ids;
    if (portfolio_) {
        for (const auto& [id, trade] : portfolio_->trades()) {
            ids.push_back(id);
        }
    }
    return ids;
}

// ═══════════════════════════════════════════════════════════════════════════
// Portfolio Info
// ═══════════════════════════════════════════════════════════════════════════

bool OREPortfolioParser::empty() const {
    return !portfolio_ || portfolio_->empty();
}

size_t OREPortfolioParser::size() const {
    return portfolio_ ? portfolio_->size() : 0;
}

} // namespace ore::analytics
