/*
 * AADC Live Risk ORE Portfolio Parser
 *
 * Wrapper around ORE's Portfolio class for use with the generic
 * AADCPricingWorker template. Provides portfolio parsing, building,
 * and trade access functionality.
 */

#pragma once

#include <ored/portfolio/portfolio.hpp>
#include <ored/portfolio/enginefactory.hpp>

#include <ql/shared_ptr.hpp>

#include <memory>
#include <string>
#include <vector>

namespace ore::analytics {

// Forward declaration
class OREConfig;

//! Portfolio parser wrapper for ORE
/*!
 * OREPortfolioParser wraps ORE's Portfolio class to provide a standardized
 * interface for portfolio parsing and building. This enables the generic
 * AADCPricingWorker template to work with ORE-specific portfolio handling.
 *
 * Usage:
 * \code
 * OREPortfolioParser parser(config);
 * parser.parse(xmlString);
 * parser.build();
 * for (const auto& [id, trade] : parser.trades()) { ... }
 * \endcode
 */
class OREPortfolioParser {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Types
    // ═══════════════════════════════════════════════════════════════════

    //! Trade map type (same as Portfolio::trades())
    using TradeMap = std::map<std::string, QuantLib::ext::shared_ptr<ore::data::Trade>>;

    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    //! Construct with OREConfig reference
    /*!
     * \param config OREConfig providing the EngineFactory for building trades
     */
    explicit OREPortfolioParser(const QuantLib::ext::shared_ptr<OREConfig>& config);

    // ═══════════════════════════════════════════════════════════════════
    // Parsing
    // ═══════════════════════════════════════════════════════════════════

    //! Parse portfolio from XML string
    /*!
     * Creates a new Portfolio and parses the XML. Does not build trades yet.
     * \param xml Portfolio XML string
     * \throws std::runtime_error if XML parsing fails
     */
    void parse(const std::string& xml);

    //! Parse and ADD to the trades already held, instead of replacing them.
    /*! Required by AADCPricingWorkerT's trade-batching path (batch size > 1),
        which merges several addTrades() payloads into one kernel. */
    void appendParse(const std::string& xml);

    //! Copy the first `n` trades into a new parser, WITHOUT removing them.
    /*! Paired with dropFirst(): the batching path records the chunk and only
        commits the removal once recording succeeded, so a failed record leaves
        the pending batch recoverable instead of destroying it. Required
        alongside appendParse() for batch size > 1. */
    std::unique_ptr<OREPortfolioParser> copyFirst(size_t n) const;

    //! Drop the first `n` trades -- the commit half of the pair.
    void dropFirst(size_t n);

    //! Parse portfolio from XML file
    /*!
     * Creates a new Portfolio and loads from file. Does not build trades yet.
     * \param filePath Path to portfolio XML file
     * \throws std::runtime_error if file loading or parsing fails
     */
    void parseFromFile(const std::string& filePath);

    //! Clear current portfolio
    void clear();

    // ═══════════════════════════════════════════════════════════════════
    // Building
    // ═══════════════════════════════════════════════════════════════════

    //! Build all trades with the engine factory
    /*!
     * Attaches pricing engines to all trades in the portfolio.
     * Must be called after parse() and before accessing trade NPVs.
     * \param context Optional context string for logging
     * \throws std::runtime_error if build fails or no portfolio parsed
     */
    void build(const std::string& context = "OREPortfolioParser::build");

    //! Build all trades with an external engine factory
    /*!
     * Used when recording through ScenarioSimMarket — the factory is built
     * with the SimMarket instead of the default TodaysMarket.
     */
    void buildWithFactory(const QuantLib::ext::shared_ptr<ore::data::EngineFactory>& factory,
                          const std::string& context = "OREPortfolioParser::buildWithFactory");

    //! Check if portfolio has been built
    bool isBuilt() const { return built_; }

    // ═══════════════════════════════════════════════════════════════════
    // Trade Access
    // ═══════════════════════════════════════════════════════════════════

    //! Get all trades (const reference)
    /*!
     * \return Map of trade ID to Trade pointer
     * \throws std::runtime_error if no portfolio parsed
     */
    const TradeMap& trades() const;

    //! Get trade by ID
    /*!
     * \param tradeId String trade ID
     * \return Trade pointer, or nullptr if not found
     */
    QuantLib::ext::shared_ptr<ore::data::Trade> getTrade(const std::string& tradeId) const;

    //! Get all trade IDs in order
    std::vector<std::string> getTradeIds() const;

    // ═══════════════════════════════════════════════════════════════════
    // Portfolio Info
    // ═══════════════════════════════════════════════════════════════════

    //! Check if portfolio is empty
    bool empty() const;

    //! Get number of trades in portfolio
    size_t size() const;

    //! Check if a portfolio has been parsed
    bool hasParsedPortfolio() const { return portfolio_ != nullptr; }

    // ═══════════════════════════════════════════════════════════════════
    // Raw Portfolio Access (for advanced use)
    // ═══════════════════════════════════════════════════════════════════

    //! Get underlying Portfolio pointer
    /*!
     * \return Portfolio pointer, may be nullptr if not parsed
     */
    const QuantLib::ext::shared_ptr<ore::data::Portfolio>& portfolio() const { return portfolio_; }

private:
    //! OREConfig for engine factory access
    QuantLib::ext::shared_ptr<OREConfig> config_;

    //! Current portfolio
    QuantLib::ext::shared_ptr<ore::data::Portfolio> portfolio_;

    //! Whether the portfolio has been built
    bool built_ = false;
};

} // namespace ore::analytics
