/*
 * AADC Live Risk ORE Portfolio Parser - Implementation
 */

#include "OREPortfolioParser.hpp"

#include <algorithm>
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

void OREPortfolioParser::appendParse(const std::string& xml) {
    // Parse and ADD, instead of replacing. AADCPricingWorkerT's trade-batching
    // path accumulates several addTrades() payloads into one kernel and cannot
    // concatenate them itself -- the format is the backend's -- so the parser
    // owns the merge. Portfolio::fromXML() already calls add() per trade, so
    // accumulation comes for free by not throwing the portfolio away.
    //
    // DUPLICATE IDS MUST BE CAUGHT HERE. Portfolio::add() is a QL_REQUIRE on
    // !has(id), but fromXML() wraps each add() in a catch that only LOGS, so a
    // collision would silently drop the trade: no throw, no return value, no
    // count. parse() could never hit this -- each call got a fresh Portfolio --
    // so the batching path introduces the window and has to close it.
    if (!portfolio_) {
        portfolio_ = QuantLib::ext::make_shared<ore::data::Portfolio>();
    }
    built_ = false;

    if (portfolio_->size() == 0) {          // nothing to collide with
        portfolio_->fromXMLString(xml);
        return;
    }

    auto incoming = QuantLib::ext::make_shared<ore::data::Portfolio>();
    incoming->fromXMLString(xml);
    for (const auto& [id, trade] : incoming->trades()) {
        QL_REQUIRE(!portfolio_->has(id),
                   "OREPortfolioParser::appendParse: trade '" << id
                   << "' is already pending in this batch");
        portfolio_->add(trade);
    }
}

std::unique_ptr<OREPortfolioParser> OREPortfolioParser::copyFirst(size_t n) const {
    // NON-DESTRUCTIVE. The batching drain records the chunk first and only
    // calls dropFirst() once recording SUCCEEDED, so a throw leaves the pending
    // batch exactly as it was. Removing first and rolling back on failure would
    // need a merge-back that must itself never fail; not removing until success
    // needs nothing.
    //
    // Trades are shared, not deep-copied: the chunk and this parser briefly
    // hold the same Trade objects. Safe because the caller drops them from
    // pending immediately on success and nothing else touches pending between.
    auto out = std::make_unique<OREPortfolioParser>(config_);
    out->portfolio_ = QuantLib::ext::make_shared<ore::data::Portfolio>();
    out->built_ = false;
    if (!portfolio_) return out;

    // Clamp before reserving: reserve(n) past the end throws length_error
    // before the loop could bound it, and this is a public method.
    const size_t take = std::min(n, portfolio_->size());
    size_t moved = 0;
    for (const auto& [id, trade] : portfolio_->trades()) {
        if (moved >= take) break;
        out->portfolio_->add(trade);
        ++moved;
    }
    return out;
}

void OREPortfolioParser::dropFirst(size_t n) {
    // The commit half of the copyFirst/dropFirst pair. Must select the SAME
    // trades copyFirst() did -- both walk Portfolio::trades() in its map order,
    // which is stable between the two calls because nothing mutates the
    // portfolio in between.
    if (!portfolio_) return;
    const size_t take = std::min(n, portfolio_->size());
    std::vector<std::string> moving;
    moving.reserve(take);
    for (const auto& [id, trade] : portfolio_->trades()) {
        if (moving.size() >= take) break;
        moving.push_back(id);
    }
    // Only now is the container mutated -- the loop above iterates it.
    for (const auto& id : moving) portfolio_->remove(id);
    built_ = false;   // contents changed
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
