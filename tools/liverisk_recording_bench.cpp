// LIVE-RISK RECORDING: ONE KERNEL PER TRADE, AT SCALE
//
// The target design is one tape per trade, whose INPUTS are the discount
// factors the trade actually needs — not the curve quotes, and not the whole
// SimMarket universe. The discount factor becomes the interface between the
// user's market and the trade kernels, so no curve construction is recorded on
// a trade tape at all.
//
// ORE already has two marking mechanisms and they sit on opposite sides of that
// idea, which is why both are measured here:
//
//   SimMarket   (AADCTaskT0Pricing)  — the inputs are the SimMarket SPREAD
//               QUOTES, marked up front for the entire configured universe.
//               The spreaded/log-linear curve is then built ON the trade tape,
//               and measurement shows that construction scales with pillar
//               count and is re-derived per tape.
//
//   DF hook     (AADCTaskIncrementalPricing) — YieldTermStructure::discount()
//               marks each discount factor as it is requested. Demand-driven:
//               a tape gets exactly the DFs its trade pulled. This is already
//               DF-as-input; the question is what it costs and whether any
//               curve machinery still lands on the tape.
//
// Reports per-trade recording time, tape size and input count for both, on a
// synthetic FX-forward book of the requested size.
//
//   ./liverisk-recording-bench [testdata/fxzero] [nTrades]

#include "OREConfig.hpp"
#include "OREKernelRecorder.hpp"
#include "OREPortfolioParser.hpp"
#include "AADCT0Kernel.hpp"

#include <orea/app/initbuilders.hpp>
#include <aadcNG/ComputeBlocks.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <algorithm>
#include <vector>

using namespace ore::analytics;

namespace {

double rssMB() {
    std::ifstream f("/proc/self/statm");
    long total = 0, resident = 0;
    f >> total >> resident;
    return static_cast<double>(resident) * 4096.0 / (1024.0 * 1024.0);
}

//! Virtual size. A per-tape reservation that is never written shows up here
//! and NOT in RSS, so the two together say whether an allocation is a real
//! memory cost or only an address-space one.
double vszMB() {
    std::ifstream f("/proc/self/statm");
    long total = 0;
    f >> total;
    return static_cast<double>(total) * 4096.0 / (1024.0 * 1024.0);
}

//! One FX-forward trade document. Value dates are spread over ~10y so the
//! trades do not all collapse onto a single pillar.
std::string makeTrade(size_t i) {
    static const char* pairs[][2] = {
        {"EUR", "USD"}, {"EUR", "GBP"}, {"EUR", "CHF"}, {"EUR", "JPY"}};
    const auto& p = pairs[i % 4];
    const int year = 2017 + static_cast<int>((i / 40) % 10);
    const int month = 1 + static_cast<int>(i % 12);
    const int day = 1 + static_cast<int>(i % 28);

    char buf[900];
    std::snprintf(buf, sizeof buf,
        "<?xml version=\"1.0\"?>\n<Portfolio>\n"
        "<Trade id=\"FXFWD_%06zu_%s%s\">\n"
        "  <TradeType>FxForward</TradeType>\n"
        "  <Envelope><CounterParty>CP</CounterParty><NettingSetId>NS</NettingSetId>"
        "<AdditionalFields/></Envelope>\n"
        "  <FxForwardData>\n"
        "    <ValueDate>%04d-%02d-%02d</ValueDate>\n"
        "    <BoughtCurrency>%s</BoughtCurrency><BoughtAmount>%d</BoughtAmount>\n"
        "    <SoldCurrency>%s</SoldCurrency><SoldAmount>%d</SoldAmount>\n"
        "  </FxForwardData>\n</Trade>\n</Portfolio>\n",
        i, p[0], p[1], year, month, day, p[0],
        1000000 + static_cast<int>(i % 9000000), p[1],
        1100000 + static_cast<int>(i % 9000000));
    return buf;
}

//! `chunk` trades in one <Portfolio> document -> ONE kernel.
std::string makeChunk(size_t first, size_t count) {
    std::string s = "<?xml version=\"1.0\"?>\n<Portfolio>\n";
    for (size_t i = first; i < first + count; ++i) {
        const std::string one = makeTrade(i);
        const auto a = one.find("<Trade ");
        const auto b = one.find("</Trade>");
        s += one.substr(a, b - a + 8) + "\n";
    }
    return s + "</Portfolio>\n";
}

struct Result {
    size_t kernels = 0, failed = 0, vars = 0, inputs = 0;
    double sec = 0.0, rssMB = 0.0;
};

Result benchChunked(const QuantLib::ext::shared_ptr<OREConfig>& config, size_t n,
                    size_t chunk, bool keepAlive, bool useThinMarket = false) {
    OREKernelRecorder::Options o;
    o.useSimMarket = false;
    o.useThinMarket = useThinMarket;
    o.verbose = false;
    o.printWarnings = false;

    std::vector<QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>> kept;
    // ONE recorder: the thin path warms the market once and caches the
    // EngineFactory on it, which is exactly what makes chunk=1 affordable.
    OREKernelRecorder rec(config, o);
    Result r;
    const double rss0 = rssMB();
    const auto t0 = std::chrono::steady_clock::now();

    for (size_t i = 0; i < n; i += chunk) {
        const size_t c = std::min(chunk, n - i);
        OREPortfolioParser parser(config);
        try {
            parser.parse(makeChunk(i, c));
            auto k = rec.record(parser);
            if (!k) { r.failed += c; continue; }
            r.kernels++;
            r.vars += CAADNG_Ctl_TapeNumVars(k->aadc_func->tapeHandle());
            r.inputs += k->market_inputs.size();
            if (keepAlive) kept.push_back(k);
        } catch (const std::exception&) { r.failed += c; }
    }
    r.sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    r.rssMB = rssMB() - rss0;
    return r;
}

Result bench(const QuantLib::ext::shared_ptr<OREConfig>& config, size_t n,
             bool useSimMarket, bool filterInputs, bool keepAlive,
             bool useThinMarket = false) {
    OREKernelRecorder::Options o;
    o.useSimMarket = useSimMarket;
    o.useThinMarket = useThinMarket;
    o.filterUnusedMarketInputs = filterInputs;
    o.verbose = false;
    o.printWarnings = false;

    std::vector<QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>> kept;
    if (keepAlive) kept.reserve(n);

    Result r;
    const double rss0 = rssMB();
    const auto t0 = std::chrono::steady_clock::now();

    // ONE recorder for the whole run: the thin path warms the market on first
    // use and caches that on the recorder, so a fresh recorder per trade would
    // re-warm (and, worse, hide the cost being measured).
    OREKernelRecorder rec(config, o);
    for (size_t i = 0; i < n; ++i) {
        OREPortfolioParser parser(config);
        try {
            parser.parse(makeTrade(i));
            auto k = rec.record(parser);
            if (!k) { r.failed++; continue; }
            r.kernels++;
            r.vars += CAADNG_Ctl_TapeNumVars(k->aadc_func->tapeHandle());
            r.inputs += k->market_inputs.size();
            if (std::getenv("DUMP_NPV") && i < 4) {
                // Drive the kernel at its RECORDING point and read the NPV.
                // A fresh workspace is uninitialised, so the inputs must be
                // written and a forward run before any output slot means
                // anything. Different marking paths must agree here or the
                // speed numbers are measuring the wrong thing.
                for (size_t j = 0; j < k->market_inputs.size(); ++j)
                    k->ws->setVal(k->market_inputs[j].second,
                                  k->recording_market_input_values[j]);
                k->aadc_func->forward(*k->ws);
                for (size_t t = 0; t < k->trade_outputs.size(); ++t)
                    std::printf("      [npv] %-24s %.6f\n",
                                k->trade_outputs[t].first.c_str(),
                                k->ws->val(k->trade_outputs[t].second));
            }
            if (i == 0 && std::getenv("DUMP_INPUTS"))
                for (const auto& mi : k->market_inputs)
                    std::printf("      [input] %s\n", mi.first.c_str());
            if (keepAlive) kept.push_back(k);
        } catch (const std::exception&) {
            r.failed++;
        }
    }

    r.sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    r.rssMB = rssMB() - rss0;
    return r;
}

void report(const char* label, const Result& r) {
    if (!r.kernels) {
        std::printf("  %-28s |  ALL %zu FAILED\n", label, r.failed);
        return;
    }
    std::printf("  %-28s | %6zu | %7zu | %6zu | %8.2f | %9.3f | %8.1f\n", label,
                r.kernels, r.vars / r.kernels, r.inputs / r.kernels, r.sec,
                1000.0 * r.sec / static_cast<double>(r.kernels), r.rssMB);
    if (r.failed)
        std::printf("  %-28s |  (%zu failed)\n", "", r.failed);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dataDir = argc > 1 ? argv[1] : "testdata/fxzero";
    const size_t n = argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 50000;

    initBuilders();
    auto config = QuantLib::ext::make_shared<OREConfig>();
    config->fromOreXml(dataDir + "/ore.xml");
    config->build();

    std::printf("\n════════════════════════════════════════════════════════════════════════════════════\n");
    std::printf(" ONE KERNEL PER TRADE — %zu FX forwards — %s\n", n, dataDir.c_str());
    std::printf("════════════════════════════════════════════════════════════════════════════════════\n");
    std::printf("  %-28s | %6s | %7s | %6s | %8s | %9s | %8s\n", "marking path", "tapes",
                "vars/tr", "inp/tr", "total(s)", "ms/trade", "RSS(MB)");
    std::printf("  -----------------------------+--------+---------+--------+----------+-----------+---------\n");

    const std::string which = argc > 3 ? argv[3] : "both";

    // BASELINE: how much of the per-trade cost is NOT tape work? Parse the same
    // documents and build the same portfolio objects, but never start a
    // recording. Whatever is left in the full number is AADC's share.
    {
        const auto t0 = std::chrono::steady_clock::now();
        size_t ok = 0;
        for (size_t i = 0; i < n; ++i) {
            OREPortfolioParser parser(config);
            try { parser.parse(makeTrade(i)); ok += parser.size(); }
            catch (const std::exception&) {}
        }
        const double sec = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        std::printf("  %-28s | %6zu | %7s | %6s | %8.2f | %9.3f | %8s\n",
                    "XML parse only (no record)", ok, "-", "-", sec,
                    1000.0 * sec / static_cast<double>(n ? n : 1), "-");
    }

    // BASELINE 2: parse + resetMarketForRecording(), still no tape. record()
    // does this per call to force a fresh lazy TodaysMarket.
    {
        const auto t0 = std::chrono::steady_clock::now();
        for (size_t i = 0; i < n; ++i) {
            OREPortfolioParser parser(config);
            try {
                parser.parse(makeTrade(i));
                config->resetMarketForRecording();
            } catch (const std::exception&) {}
        }
        const double sec = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        std::printf("  %-28s | %6zu | %7s | %6s | %8.2f | %9.3f | %8s\n",
                    "  + resetMarketForRecording", n, "-", "-", sec,
                    1000.0 * sec / static_cast<double>(n ? n : 1), "-");
    }

    // Warm-up: the first recording pays one-off lazy TodaysMarket build, which
    // would otherwise land entirely on whichever path is measured first.
    (void)bench(config, 5, false, false, false);

    if (which == "batch") {
        // BATCHED RE-RECORD. Trades arrive one at a time. The OPEN batch holds
        // up to B of them; every arrival re-records the whole open batch and
        // REPLACES its kernel, so one kernel always serves up to B trades.
        // When the batch fills it is sealed (kernel kept) and a new one opens.
        //
        // Cost shape: adding trade k of a batch records k trades, so a batch of
        // B costs B(B+1)/2 trade-recordings instead of B -- CPU amplification
        // ~B/2 -- in exchange for B times fewer live kernels.
        const size_t B = argc > 4 ? std::strtoul(argv[4], nullptr, 10) : 50;

        OREKernelRecorder::Options o;
        o.useThinMarket = true;
        o.verbose = false;
        o.printWarnings = false;
        OREKernelRecorder rec(config, o);

        std::vector<QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>> sealed;
        QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel> openKernel;
        std::vector<std::string> openTrades;
        size_t reRecords = 0, tradeRecordings = 0;

        const double rss0 = rssMB();
        const auto t0 = std::chrono::steady_clock::now();

        for (size_t i = 0; i < n; ++i) {
            // one <Trade> element, without its Portfolio wrapper
            const std::string one = makeTrade(i);
            const auto a = one.find("<Trade ");
            const auto b = one.find("</Trade>");
            openTrades.push_back(one.substr(a, b - a + 8));

            std::string doc = "<?xml version=\"1.0\"?>\n<Portfolio>\n";
            for (const auto& t : openTrades) doc += t + "\n";
            doc += "</Portfolio>\n";

            OREPortfolioParser parser(config);
            try {
                parser.parse(doc);
                auto k = rec.record(parser);
                if (k) {
                    openKernel = k;          // REPLACES the previous kernel;
                    ++reRecords;             // the old one is freed here
                    tradeRecordings += openTrades.size();
                }
            } catch (const std::exception&) {}

            if (openTrades.size() >= B) {    // seal and start a new batch
                if (openKernel) sealed.push_back(openKernel);
                openKernel.reset();
                openTrades.clear();
            }
        }
        if (openKernel) sealed.push_back(openKernel);

        const double sec = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        const double rssd = rssMB() - rss0;
        std::printf("  batch=%-5zu | %6zu | %7zu | %8.2f | %9.3f | %8.1f | %10zu\n",
                    B, sealed.size(),
                    sealed.empty() ? 0
                        : CAADNG_Ctl_TapeNumVars(sealed[0]->aadc_func->tapeHandle()),
                    sec, 1000.0 * sec / double(n), rssd, tradeRecordings);
        return 0;
    }

    if (which == "hybrid") {
        // HYBRID. A new trade is recorded SOLO immediately, so it is priceable
        // at once for the cost of one small tape. When B singles accumulate they
        // are re-recorded ONCE as a batch kernel and the B solo kernels are
        // dropped. Each trade is therefore recorded exactly TWICE (amplification
        // 2, not (B+1)/2), while steady-state memory is the batch layout plus at
        // most B-1 live singles.
        const size_t B = argc > 4 ? std::strtoul(argv[4], nullptr, 10) : 50;

        OREKernelRecorder::Options o;
        o.useThinMarket = true;
        o.verbose = false;
        o.printWarnings = false;
        OREKernelRecorder rec(config, o);

        std::vector<QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>> sealed;
        std::vector<QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>> singles;
        std::vector<std::string> openTrades;
        size_t tradeRecordings = 0;

        const double rss0 = rssMB();
        const auto t0 = std::chrono::steady_clock::now();

        for (size_t i = 0; i < n; ++i) {
            const std::string one = makeTrade(i);
            const auto a = one.find("<Trade ");
            const auto b = one.find("</Trade>");
            const std::string elem = one.substr(a, b - a + 8);
            openTrades.push_back(elem);

            // 1) solo kernel, available immediately
            {
                OREPortfolioParser parser(config);
                try {
                    parser.parse(one);
                    auto k = rec.record(parser);
                    if (k) { singles.push_back(k); ++tradeRecordings; }
                } catch (const std::exception&) {}
            }

            // 2) batch fills -> one re-record, drop the singles
            if (openTrades.size() >= B) {
                std::string doc = "<?xml version=\"1.0\"?>\n<Portfolio>\n";
                for (const auto& t : openTrades) doc += t + "\n";
                doc += "</Portfolio>\n";
                OREPortfolioParser parser(config);
                try {
                    parser.parse(doc);
                    auto k = rec.record(parser);
                    if (k) { sealed.push_back(k); tradeRecordings += openTrades.size(); }
                } catch (const std::exception&) {}
                singles.clear();      // the batch kernel supersedes them
                openTrades.clear();
            }
        }

        const double sec = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        const double rssd = rssMB() - rss0;
        std::printf("  hybrid=%-4zu | %6zu | %7zu | %8.2f | %9.3f | %8.1f | %10zu\n",
                    B, sealed.size(),
                    sealed.empty() ? 0
                        : CAADNG_Ctl_TapeNumVars(sealed[0]->aadc_func->tapeHandle()),
                    sec, 1000.0 * sec / double(n), rssd, tradeRecordings);
        return 0;
    }

    if (which == "mem") {
        // WHERE DOES 18.5 KB PER TAPE GO? An FX forward is 24 tape vars, so the
        // tape itself cannot be it. Record the same book four times, each run
        // RETAINING a different subset, and diff the resident set. Anything the
        // run does not retain is freed, so the delta isolates that component.
        const size_t nn = n;
        struct Mode { const char* name; int keep; };
        const Mode modes[] = {
            {"nothing retained (baseline)", 0},
            {"AADCFunctions (tape) only",   1},
            {"kernel, workspace released",  2},
            {"kernel + workspace (full)",   3},
        };
        std::printf("  %-32s | %8s | %12s\n", "retained", "RSS(MB)", "bytes/trade");
        std::printf("  ---------------------------------+----------+-------------\n");

        for (const auto& m : modes) {
            OREKernelRecorder::Options o;
            o.useThinMarket = true;
            o.verbose = false;
            o.printWarnings = false;
            OREKernelRecorder rec(config, o);

            std::vector<QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>> keptK;
            std::vector<std::shared_ptr<aadc::AADCFunctions<__m256d>>> keptF;
            const double rss0 = rssMB();
            const double vsz0 = vszMB();
            uint64_t tapeBytes = 0;

            for (size_t i = 0; i < nn; ++i) {
                OREPortfolioParser parser(config);
                try {
                    parser.parse(makeTrade(i));
                    auto k = rec.record(parser);
                    if (!k) continue;
                    if (i == 0) {
                        auto th = k->aadc_func->tapeHandle();
                        tapeBytes = CAADNG_Ctl_TapeCopyBytes(th, nullptr, 0);
                        if (m.keep == 0) {
                            std::printf("  %-32s | %8s | %12llu\n",
                                        "  (segments on tape)", "-",
                                        (unsigned long long)(
                                            CAADNG_Ctl_TapeCheckPointCount(th) + 1));
                            const uint64_t nc = CAADNG_Ctl_TapeConstantsCount(th);
                            std::printf("  %-32s | %8s | %12llu\n",
                                        "  (tape numVars)", "-",
                                        (unsigned long long)CAADNG_Ctl_TapeNumVars(th));
                            std::printf("  %-32s | %8s | %12llu\n",
                                        "  (interned constants, doubles)", "-",
                                        (unsigned long long)nc);
                            std::printf("  %-32s | %8s | %12.0f\n",
                                        "  (constants pool bytes)", "-",
                                        static_cast<double>(nc) * 8.0);
                        }
                    }
                    if (m.keep == 1) keptF.push_back(k->aadc_func);
                    else if (m.keep == 2) { k->ws.reset(); keptK.push_back(k); }
                    else if (m.keep == 3) keptK.push_back(k);
                } catch (const std::exception&) {}
            }
            const double d = rssMB() - rss0;
            std::printf("  %-32s | %8.1f | %12.0f   VSZ+%.0fMB (%.0f B/trade)\n",
                        m.name, d,
                        d * 1024.0 * 1024.0 / static_cast<double>(nn),
                        vszMB() - vsz0,
                        (vszMB() - vsz0) * 1024.0 * 1024.0 / static_cast<double>(nn));
            if (m.keep == 0)
                std::printf("  %-32s | %8s | %12llu\n", "  (serialized tape bytes)", "-",
                            (unsigned long long)tapeBytes);
        }
        return 0;
    }

    if (which == "one") {
        const size_t chunk = argc > 4 ? std::strtoul(argv[4], nullptr, 10) : 1;
        const bool thin = !(argc > 5 && std::string(argv[5]) == "dfhook");
        Result r = benchChunked(config, n, chunk, /*keepAlive=*/true, thin);
        char lab[80];
        std::snprintf(lab, sizeof lab, "%s chunk=%zu",
                      thin ? "thin" : "dfhook", chunk);
        if (!r.kernels) { std::printf("  %-28s | ALL FAILED\n", lab); return 1; }
        std::printf("  %-28s | %6zu | %7zu | %6zu | %8.2f | %9.3f | %8.1f\n",
                    lab, r.kernels, r.vars / r.kernels, r.inputs / r.kernels,
                    r.sec, 1000.0 * r.sec / static_cast<double>(n), r.rssMB);
        return 0;
    }

    if (which == "chunk") {
        std::printf("\n  chunk = trades packed into ONE kernel. Larger chunks amortise\n"
                    "  the per-record fixed cost (EngineFactory + curve bootstrap)\n"
                    "  but a burst cannot be committed until the whole chunk records.\n\n");
        for (size_t c : {size_t(1), size_t(5), size_t(20), size_t(100),
                         size_t(500), size_t(2000)}) {
            Result r = benchChunked(config, n, c, false);
            char lab[64];
            std::snprintf(lab, sizeof lab, "chunk = %zu", c);
            if (!r.kernels) { std::printf("  %-28s | ALL FAILED\n", lab); continue; }
            std::printf("  %-28s | %6zu | %7zu | %6zu | %8.2f | %9.3f | %8.1f\n",
                        lab, r.kernels, r.vars / r.kernels, r.inputs / r.kernels,
                        r.sec, 1000.0 * r.sec / static_cast<double>(n), r.rssMB);
        }
        std::printf("\n  (vars/tr and inp/tr columns are PER KERNEL here, not per trade)\n");
        return 0;
    }

    if (which == "thin" || which == "both" || which == "df")
        report("THIN market (DF inputs)",
               bench(config, n, false, false, true, true));
    if (which == "df" || which == "both")
        report("DF hook (demand-driven)", bench(config, n, false, false, true));
    if (which == "sim" || which == "both") {
        report("SimMarket quotes", bench(config, n, true, false, true));
        report("SimMarket quotes, filtered", bench(config, n, true, true, true));
    }

    std::printf("\n");
    return 0;
}
