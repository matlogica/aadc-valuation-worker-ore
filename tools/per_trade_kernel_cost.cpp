// ONE KERNEL PER TRADE — what does it actually cost?
//
// The simple design for live risk is: every trade gets its own tape. Per-trade
// risk is then just that tape's reverse (no cone needed), and adding a trade
// intraday touches nothing that already exists.
//
// The question is whether it is affordable, and the thing that decides it is
// NOT the trade — it is how many market inputs each tape marks. The SimMarket
// universe comes from simmarket.xml and is sized for the desk, so by default a
// one-trade tape marks every pillar of every configured curve, whether that
// trade reads it or not. N trades then cost N * (whole universe).
//
// This measures, per layout:
//   * tape variables and marked inputs, per kernel
//   * total across the book, against ONE fat kernel for the same book
//   * process RSS, so the per-tape overhead is visible and not inferred

#include "OREConfig.hpp"
#include "OREKernelRecorder.hpp"
#include "OREPortfolioParser.hpp"
#include "AADCT0Kernel.hpp"

#include <orea/app/initbuilders.hpp>
#include <aadcNG/ComputeBlocks.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using namespace ore::analytics;

namespace {

std::string slurp(const std::string& p) {
    std::ifstream f(p);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

//! Resident set size in MB, straight from /proc — the only honest answer about
//! what N tapes cost, since per-tape overhead is not just numVars.
double rssMB() {
    std::ifstream f("/proc/self/statm");
    long total = 0, resident = 0;
    f >> total >> resident;
    return static_cast<double>(resident) * 4096.0 / (1024.0 * 1024.0);
}

//! Split a portfolio XML into one <Portfolio> document per <Trade>.
std::vector<std::string> splitTrades(const std::string& xml) {
    std::vector<std::string> out;
    const std::regex re("<Trade\\b[\\s\\S]*?</Trade>");
    for (std::sregex_iterator it(xml.begin(), xml.end(), re), e; it != e; ++it)
        out.push_back("<?xml version=\"1.0\"?>\n<Portfolio>\n" + it->str() +
                      "\n</Portfolio>\n");
    return out;
}

struct Totals {
    size_t kernels = 0, vars = 0, inputs = 0;
    double recordSec = 0.0, rssDeltaMB = 0.0;
};

Totals recordEach(const QuantLib::ext::shared_ptr<OREConfig>& config,
                  const std::vector<std::string>& docs, bool filter,
                  bool keepAlive) {
    OREKernelRecorder::Options o;
    o.useSimMarket = true;
    o.verbose = false;
    o.filterUnusedMarketInputs = filter;

    // Hold every kernel alive when asked: N live tapes is the actual live-risk
    // steady state, and releasing each one would hide the memory question.
    std::vector<QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>> kept;
    Totals t;
    const double rss0 = rssMB();
    const auto c0 = std::chrono::steady_clock::now();

    for (const auto& doc : docs) {
        OREKernelRecorder rec(config, o);
        OREPortfolioParser parser(config);
        parser.parse(doc);
        auto k = rec.record(parser);
        if (!k) continue;
        t.kernels++;
        t.vars += CAADNG_Ctl_TapeNumVars(k->aadc_func->tapeHandle());
        t.inputs += k->market_inputs.size();
        if (keepAlive) kept.push_back(k);
    }

    t.recordSec = std::chrono::duration<double>(
                      std::chrono::steady_clock::now() - c0).count();
    t.rssDeltaMB = rssMB() - rss0;
    return t;
}

void report(const char* label, const Totals& t, size_t nTrades) {
    std::printf("  %-34s | %5zu | %9zu | %7zu | %7.2f | %8.1f\n", label,
                t.kernels, t.vars, t.inputs, t.recordSec, t.rssDeltaMB);
    if (t.kernels && nTrades)
        std::printf("  %-34s | %5s | %9zu | %7zu | %7s | %8s\n",
                    "   ...per trade", "", t.vars / t.kernels,
                    t.inputs / t.kernels, "", "");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dataDir = argc > 1 ? argv[1] : "testdata/fxcash";
    initBuilders();

    auto config = QuantLib::ext::make_shared<OREConfig>();
    config->fromOreXml(dataDir + "/ore.xml");
    config->build();

    const std::string book = slurp(dataDir + "/Input/portfolio.xml");
    const auto docs = splitTrades(book);

    std::printf("\n═══════════════════════════════════════════════════════════════════════════════\n");
    std::printf(" ONE KERNEL PER TRADE — %s (%zu trades)\n", dataDir.c_str(), docs.size());
    std::printf("═══════════════════════════════════════════════════════════════════════════════\n");
    std::printf("  %-34s | %5s | %9s | %7s | %7s | %8s\n",
                "layout", "tapes", "tape vars", "inputs", "rec (s)", "RSS (MB)");
    std::printf("  -----------------------------------+-------+-----------+---------+---------+---------\n");

    // ONE fat kernel for the whole book — the reference point.
    report("one kernel, whole book", recordEach(config, {book}, false, true),
           docs.size());
    report("one kernel, whole book, filtered",
           recordEach(config, {book}, true, true), docs.size());

    // N thin kernels, one per trade.
    report("kernel per trade", recordEach(config, docs, false, true), docs.size());
    report("kernel per trade, filtered",
           recordEach(config, docs, true, true), docs.size());

    std::printf("\n");
    return 0;
}
