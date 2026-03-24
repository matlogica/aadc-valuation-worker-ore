//#include <ql/utilities/null.hpp>

#include "pyaadc.hpp"
#include "ql/cashflows/cashflows.hpp"
#include "ql/pricingengine.hpp"
#include "ql/pricingengines/swap/discountingswapengine.hpp"

#include <aadc/idouble.h>
#include <aadc/ibool.h>
#include <aadc/icomplex.h>

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>
#include <pybind11/eigen.h>
#include <pybind11/stl.h>

#include <ql/types.hpp>
#include <ql/time/date.hpp>
#include <ql/settings.hpp>
#include <ql/time/daycounters/actual365fixed.hpp>
#include <ql/termstructures/yield/zerocurve.hpp>
#include <ql/types.hpp>
#include <ql/time/daycounter.hpp>
#include <ql/shared_ptr.hpp>
#include <ql/indexes/ibor/eonia.hpp>
#include <ql/instruments/makeois.hpp>
#include <ql/cashflows/fixedratecoupon.hpp>
#include <ql/cashflows/floatingratecoupon.hpp>

#include <aadcext/ql/solver1d.hpp>
#include <aadcext/ql/levenbergmarquardt.hpp>

#include <orea/app/oreapp.hpp>
#include <orea/app/initbuilders.hpp>

#include <orea/aadc/AADCT0Kernel.hpp>
#include <orea/aadc/OREConfig.hpp>
#include <orea/aadc/AADCPricingWorker.hpp>

#include <qle/version.hpp>


#include <pybind11/numpy.h>
#include <pybind11/pytypes.h>

#include "pyaadc_quantlib.hpp"

// type_caster<idouble> is now defined in pyaadc.hpp

#include <sstream>

// If I move this to pyaadc.hpp, I get error???
inline void to_std_vector(std::vector<idouble> &v, const std::vector<py::object> &pyv) {
    v.resize(pyv.size());
    for (size_t i = 0; i < pyv.size(); ++i) {
        if (py::type::of(pyv[i]) == py::type::of<idouble>()) {
            v[i] = pyv[i].cast<idouble>();
        } else {
            v[i] = pyv[i].cast<double>();
        }
    }
}


namespace py = pybind11;
namespace ql = QuantLib;


namespace ore {
  namespace analytics {
  QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel> recordAADCt0Kernel(OREApp& oreApp);
  std::vector<std::tuple<std::string, double, std::string, std::string>>
  priceIncrementalPortfolio(OREApp& oreApp, const std::string& tradesXml);
  QuantLib::ext::shared_ptr<AADCT0LiveRiskKernel>
  recordIncrementalKernel(OREApp& oreApp, const std::string& tradesXml);
  }
}


//PYBIND11_MODULE(_aadc_ore, m)
void bind_AADC_ORE_LIGHT(pybind11::module & m)
{
  std::cout << "Registering AADC ORE bindings" << std::endl;

  ore::analytics::initBuilders();

  using namespace ore::data;
  using namespace ore::analytics;

  // class NPVCube {
  //   public:
  // virtual Size numIds() const = 0;
  // virtual Size numDates() const = 0;
  // virtual Size samples() const = 0;
  // virtual Size depth() const = 0;
  
  {
    py::class_<NPVCube, std::shared_ptr<NPVCube> > c(m, "NPVCube");
    c.def("num_ids", &NPVCube::numIds);
    c.def("num_dates", &NPVCube::numDates);
    c.def("samples", &NPVCube::samples);
    c.def("depth", &NPVCube::depth);
    c.def("ids_and_indexes", &NPVCube::idsAndIndexes);
    c.def("dates", &NPVCube::dates);
    c.def("asof", &NPVCube::asof);

    // mtms = cube.get(i, j, k) # mtms is a vector holding all simulations
    // sum += np.sum(mtms)

    // return numpy array for all samples()
    c.def("get", [](const NPVCube &cube, size_t i, size_t j, size_t k) {
      py::array_t<double> res;
      res.resize({cube.samples()});
      auto r = res.mutable_unchecked<1>();
      for (size_t s = 0; s < cube.samples(); ++s) {
        r(s) = AAD_PASSIVE(cube.get(i, j, s, k));
      }
      return res;
    });

    //    bool isExpired(Size id, Size date) const {
    c.def("is_expired", [](const NPVCube &cube, size_t id, size_t date) {
      return cube.isExpired(id, date);
    }, py::arg("id"), py::arg("date"));

  }

  {
    py::class_<OREApp> c(m, "OREApp");
    c.def(py::init<const QuantLib::ext::shared_ptr<Parameters>&, bool>());
    c.def(py::init([](const std::string &inputFile) {
      auto params = QuantLib::ext::make_shared<Parameters>();
      params->fromFile(inputFile);
      return OREApp(params, true);
    }));

    c.def("run", [](OREApp &app) {
      app.run();
    });
    // std::set<std::string> getCubeNames();
    // QuantLib::ext::shared_ptr<NPVCube> getCube(std::string cubeName);
    c.def("get_cube_names", [](OREApp &app) {
      std::set<std::string> names = app.getCubeNames();

      std::vector<std::string> names_vec(names.begin(), names.end());
      return names_vec;
    });
    c.def("get_cube", [](OREApp &app, const std::string &name) {
      return app.getCube(name);
    });
    c.def("skip_writing_cube", [](OREApp &app) {
      app.skip_writing_cube = true;
    });


    // recordAADCt0Kernel
    c.def("recordAADCt0Kernel", &ore::analytics::recordAADCt0Kernel);

    // recordIncrementalKernel - record AADC kernel for incremental pricing
    c.def("recordIncrementalKernel", [](OREApp &app, const std::string &tradesXml) {
      return ore::analytics::recordIncrementalKernel(app, tradesXml);
    }, py::arg("trades_xml"),
    R"doc(
    Record an AADC kernel for incremental pricing using the existing market.

    Discount factors are marked as inputs (identified by curveId/date) and
    trade NPVs as outputs. Returns an AADCT0LiveRiskKernel that can be used
    for forward/reverse AD computation.

    Args:
        trades_xml: XML string containing the portfolio (standard ORE portfolio format)

    Returns:
        AADCT0LiveRiskKernel with discount factor inputs and NPV outputs
    )doc");

    // priceIncrementalPortfolio - price new trades using existing market data
    c.def("priceIncrementalPortfolio", [](OREApp &app, const std::string &tradesXml) {
      auto results = ore::analytics::priceIncrementalPortfolio(app, tradesXml);
      py::list pyResults;
      for (const auto& [tradeId, npv, ccy, errorMsg] : results) {
        py::dict d;
        d["trade_id"] = tradeId;
        d["npv"] = npv;
        d["currency"] = ccy;
        d["error"] = errorMsg;
        d["status"] = errorMsg.empty() ? "OK" : "ERROR";
        pyResults.append(d);
      }
      return pyResults;
    }, py::arg("trades_xml"),
    R"doc(
    Price an incremental portfolio using the existing market from a previously run OREApp.

    This function allows pricing new trades using the market data and curves already
    built by a prior call to run() or recordAADCt0Kernel(). This avoids the overhead
    of reloading market data and rebuilding curves for each new trade.

    Args:
        trades_xml: XML string containing the portfolio to price (standard ORE portfolio format)

    Returns:
        List of dicts with keys: trade_id, npv, currency, error, status

    Example:
        >>> ore = OREApp("ore.xml")
        >>> ore.run()
        >>> xml = '''<Portfolio><Trade id="NewTrade">...</Trade></Portfolio>'''
        >>> results = ore.priceIncrementalPortfolio(xml)
        >>> for r in results:
        ...     print(f"{r['trade_id']}: {r['npv']:.2f} {r['currency']}")
    )doc");
  }
/*
class AADCT0LiveRiskKernel {
public:
    QuantLib::ext::shared_ptr<aadc::AADCFunctions<__m256d>> aadc_func;

    int num_active_to_passive;
    std::string active_to_passive_locs;
    std::string ops_stats;
    std::string rec_stats;

    std::vector<std::pair<std::string, aadc::AADCArgument>> market_inputs;
    std::vector<double> recording_market_input_values; // values used during recording
    std::vector<std::pair<std::string, aadc::AADCResult>> trade_outputs;
    std::vector<double> trade_weights;

    std::vector<std::string> curve_names;
    std::vector<QuantLib::Date> curve_grid;
    std::vector<std::vector<aadc::AADCResult>> curve_outputs;

    
    std::shared_ptr<aadc::AADCWorkSpace<__m256d>> ws;

    double kernel_time_sec;
};

*/
{
  py::class_<AADCT0LiveRiskKernel, std::shared_ptr<AADCT0LiveRiskKernel> > c(m, "AADCT0LiveRiskKernel");
  c.def(py::init<>());
  c.def("num_active_to_passive", [](const AADCT0LiveRiskKernel &kernel) {
    return kernel.num_active_to_passive;
  });
  c.def("active_to_passive_locs", [](const AADCT0LiveRiskKernel &kernel) {
    return kernel.active_to_passive_locs;
  });
  c.def("ops_stats", [](const AADCT0LiveRiskKernel &kernel) {
    return kernel.ops_stats;
  });
  c.def("rec_stats", [](const AADCT0LiveRiskKernel &kernel) {
    return kernel.rec_stats;
  });
  c.def("market_inputs", [](const AADCT0LiveRiskKernel &kernel) {
    std::vector<std::string> ids;
    for (const auto &p : kernel.market_inputs) {
      ids.push_back(p.first);
    }
    return ids;
  });
  c.def("recording_market_input_values", [](const AADCT0LiveRiskKernel &kernel) {
    std::vector<double> values;
    for (const auto &v : kernel.recording_market_input_values) {
      values.push_back(v);
    }
    return values;
  });
  c.def("recording_market_input_types", [](const AADCT0LiveRiskKernel &kernel) {
    // Return types as integers: 0=DiscountFactor, 1=Quote, 2=Fixing
    std::vector<int> types;
    for (const auto &t : kernel.recording_market_input_types) {
      types.push_back(static_cast<int>(t));
    }
    return types;
  }, "Get market input types (0=DiscountFactor, 1=Quote, 2=Fixing)");
  c.def("trade_outputs", [](const AADCT0LiveRiskKernel &kernel) {
    std::vector<std::string> ids;
    for (const auto &p : kernel.trade_outputs) {
      ids.push_back(p.first);
    }
    return ids;
  });
  c.def("trade_weights", [](const AADCT0LiveRiskKernel &kernel) {
    std::vector<double> weights;
    for (const auto &w : kernel.trade_weights) {
      weights.push_back(w);
    }
    return weights;
  });
  c.def("kernel_time_sec", [](const AADCT0LiveRiskKernel &kernel) {
    return kernel.kernel_time_sec;
  });
  c.def("market_input_ids", [](const AADCT0LiveRiskKernel &kernel) {
    std::vector<std::string> ids;
    for (const auto &p : kernel.market_inputs) {
      ids.push_back(p.first);
    }
    return ids;
  });
  c.def("get_trade_ids", [](const AADCT0LiveRiskKernel &kernel) {
    std::vector<std::string> ids;
    for (const auto &p : kernel.trade_outputs) {
      ids.push_back(p.first);
    }
    return ids;
  });
  c.def("market_input_values", [](const AADCT0LiveRiskKernel &kernel) {
    std::vector<double> values;
    for (const auto &v : kernel.recording_market_input_values) {
      values.push_back(v);
    }
    return values;
  });
  c.def("calculate_prices", [](const AADCT0LiveRiskKernel &kernel, const std::vector<double> &current_market_values) {
    for (size_t i = 0; i < current_market_values.size(); ++i) {
      kernel.ws->setVal(kernel.market_inputs[i].second, current_market_values[i]);
    }
    kernel.kernel_runner->forward();
//    kernel.aadc_func->forward(*(kernel.ws));
    std::vector<double> prices;
    for (const auto &p : kernel.trade_outputs) {
      prices.push_back(kernel.ws->valp(p.second)[0]);
    }
    return prices;
  });
  c.def("calculate_delta", [](const AADCT0LiveRiskKernel &kernel) {

    kernel.ws->resetDiff(); // Can be removed?
    
    for (int trade_i = 0; trade_i < kernel.trade_outputs.size(); ++trade_i) {
      kernel.ws->setDiff(kernel.trade_outputs[trade_i].second, kernel.trade_weights[trade_i]);
    }
    // zero out curve risks
    for (size_t i = 0; i < kernel.curve_names.size(); ++i) {
      for (size_t j = 0; j < kernel.curve_grid.size(); ++j) {
        kernel.ws->setDiff(kernel.curve_outputs[i][j], 0.0);
      }
    }

    kernel.kernel_runner->reverse();

    std::vector<double> deltas;
    for (const auto &p : kernel.market_inputs) {
      deltas.push_back(kernel.ws->diffp(p.second)[0]);
    }
    return deltas;
  });
  c.def("calculate_non_zero_delta", [](const AADCT0LiveRiskKernel &kernel) {

    kernel.ws->resetDiff();

    for (int trade_i = 0; trade_i < kernel.trade_outputs.size(); ++trade_i) {
      kernel.ws->setDiff(kernel.trade_outputs[trade_i].second, kernel.trade_weights[trade_i]);
    }

    kernel.kernel_runner->reverse();

    std::vector<std::pair<std::string, double>> deltas;
    for (const auto &p : kernel.market_inputs) {
      double delta = kernel.ws->diffp(p.second)[0];
      if (delta != 0.0) {
        deltas.push_back(std::make_pair(p.first, delta));
      }
    }
    return deltas;
  });

  c.def("get_kernel_block_states", [](const AADCT0LiveRiskKernel &kernel) {
    return getAADCKernelBlockStates(kernel.kernel_runner->block_states, kernel.kernel_runner->top_block->sub_blocks);
  });

  c.def("get_curve_names", [](const AADCT0LiveRiskKernel &kernel) {
    return kernel.curve_names;
  });
  c.def("get_curve_grid", [](const AADCT0LiveRiskKernel &kernel) {
    return kernel.curve_grid;
  });

  c.def("get_curve_discount_factors", [](const AADCT0LiveRiskKernel &kernel, const std::string &curve_name) {
    py::array_t<double> res;
    for (size_t i = 0; i < kernel.curve_names.size(); ++i) {
      if (kernel.curve_names[i] == curve_name) {
        res.resize({kernel.curve_grid.size()});
        auto r = res.mutable_unchecked<1>();
        for (size_t j = 0; j < kernel.curve_grid.size(); ++j) {
          r(j) = kernel.ws->valp(kernel.curve_outputs[i][j])[0];
        }
        break;
      }
    }
    return res;
    });
  
  c.def("set_curve_risk_to_zero", [](const AADCT0LiveRiskKernel &kernel) {
    for (size_t i = 0; i < kernel.curve_names.size(); ++i) {
      for (size_t j = 0; j < kernel.curve_grid.size(); ++j) {
        kernel.ws->setDiff(kernel.curve_outputs[i][j], 0.0);
      }
    }
  });

  // get list of curves and 2d numpy array of discount factors ajoints and return numpy array of deltas w.r.t. each input
  c.def("curve_risk_to_market", [](const AADCT0LiveRiskKernel &kernel, const std::vector<std::string>& curve_names, const py::array_t<double>& curve_risk) {
    
    kernel.ws->resetDiff(); // Can be removed?

    auto curve_risk_unchecked = curve_risk.unchecked<2>();
    // check dimensions
    if (curve_risk_unchecked.shape(0) != curve_names.size()) {
      throw std::runtime_error("curve_risk.shape[0] != curve_names.size()");
    }
    if (curve_risk_unchecked.shape(1) != kernel.curve_grid.size()) {
      throw std::runtime_error("curve_risk.shape[1] != curve_grid.size()");
    }

    for (size_t my_crv_i = 0; my_crv_i < kernel.curve_names.size(); ++my_crv_i) {
      bool curve_found = false;
      for (size_t i = 0; i < curve_names.size(); ++i) {
        if (kernel.curve_names[my_crv_i] == curve_names[i]) {
          curve_found = true;
          for (size_t j = 0; j < kernel.curve_grid.size(); ++j) {
            kernel.ws->setDiff(kernel.curve_outputs[my_crv_i][j], curve_risk_unchecked(i, j));
          }
          break;
        }
      }
      if (!curve_found) {
        for (size_t j = 0; j < kernel.curve_grid.size(); ++j) {
          kernel.ws->setDiff(kernel.curve_outputs[my_crv_i][j], 0.0);
        }
      }
    }

    for (int trade_i = 0; trade_i < kernel.trade_outputs.size(); ++trade_i) {
      kernel.ws->setDiff(kernel.trade_outputs[trade_i].second, 0.0);
    }

    kernel.kernel_runner->reverse();

    std::vector<std::pair<std::string, double>> deltas;
    for (const auto &p : kernel.market_inputs) {
      double delta = kernel.ws->diffp(p.second)[0];
      if (delta != 0.0) {
        deltas.push_back(std::make_pair(p.first, delta));
      }
    }
    return deltas;
  });

  c.def("check_aad_with_fd", [](const AADCT0LiveRiskKernel &kernel) {
    auto* res = &kernel;
    
    std::vector<std::pair<std::string, double>> market_inputs_fd_delta;

    std::vector<std::pair<std::string, double>> market_inputs_aad_delta;

    auto kernel_runner = res->kernel_runner;

    {
        boost::timer::cpu_timer timer;
        for (int i = 0; i < res->market_inputs.size(); i++) {
            res->ws->setVal(res->market_inputs[i].second, res->recording_market_input_values[i]);
        }

        kernel_runner->forward();

        // Print pricing results
        for (auto& i : res->trade_outputs) {
            std::cout << "Trade output: " << i.first << " = " << res->ws->valp(i.second)[0] << std::endl;
        }

        for (auto& i : res->trade_outputs) {
            res->ws->setDiff(i.second, 1.0);
        }
//        res->aadc_func->reverse(*(res->ws));
        kernel_runner->reverse();

        for (auto& i : res->market_inputs) {
//            std::cout << "Market input: " << i.first << " = " << res->ws->diffp(i.second)[0] << std::endl;
            market_inputs_aad_delta.push_back(std::make_pair(i.first, res->ws->diffp(i.second)[0]));
        }
    }

    for (int mr_i = 0; mr_i < res->market_inputs.size(); mr_i++) {
      double h = 1e-6;

      double v = res->ws->valp(res->market_inputs[mr_i].second)[0];
      // bump-up
      res->ws->setVal(res->market_inputs[mr_i].second, v + h);
      res->kernel_runner->forward();
      double price_up = res->ws->valp(res->trade_outputs[0].second)[0];
      // bump-down
      res->ws->setVal(res->market_inputs[mr_i].second, v - h);
      res->kernel_runner->forward();
      double price_down = res->ws->valp(res->trade_outputs[0].second)[0];
      // reset
      res->ws->setVal(res->market_inputs[mr_i].second, v);

      double delta = (price_up - price_down) / (2 * h);
      market_inputs_fd_delta.push_back(std::make_pair(res->market_inputs[mr_i].first, delta));

      std::cout << "MR ID: " << res->market_inputs[mr_i].first << " AAD delta: " << market_inputs_aad_delta[mr_i].second << ", FD delta: " << delta << std::endl;
//        std::cout << "next" << std::endl;
  }

  for (int mr_i = 0; mr_i < res->market_inputs.size(); mr_i++) {
      std::cout << "MR ID: " << res->market_inputs[mr_i].first << " AAD delta: " << market_inputs_aad_delta[mr_i].second << ", FD delta: " << market_inputs_fd_delta[mr_i].second << std::endl;
  }

  });

}

// ═══════════════════════════════════════════════════════════════════════════
// OREConfig bindings
// ═══════════════════════════════════════════════════════════════════════════
{
  py::class_<OREConfig, QuantLib::ext::shared_ptr<OREConfig>> c(m, "OREConfig",
    R"doc(
    Configuration holder for ORE market, curves, and pricing engines.

    Load configurations from files or XML strings, then call build() to
    construct the TodaysMarket and EngineFactory.

    Example:
        config = OREConfig()
        config.set_asof_date("2024-01-15")
        config.set_base_currency("EUR")
        config.load_conventions("Input/conventions.xml")
        config.load_curve_config("Input/curveconfig.xml")
        config.load_market_config("Input/todaysmarket.xml")
        config.load_pricing_engine("Input/pricingengine.xml")
        config.load_market_data("Input/market.txt", "Input/fixings.txt")
        config.build()
    )doc");

  c.def(py::init<>());

  // Setters
  c.def("set_asof_date",
    py::overload_cast<const std::string&>(&OREConfig::setAsOfDate),
    py::arg("date"),
    "Set valuation date (format: YYYY-MM-DD)");
  c.def("set_base_currency", &OREConfig::setBaseCurrency, py::arg("currency"),
    "Set base currency (e.g., 'EUR', 'USD')");

  // Load from files
  c.def("load_conventions", &OREConfig::loadConventions, py::arg("path"),
    "Load conventions from XML file");
  c.def("load_curve_config", &OREConfig::loadCurveConfig, py::arg("path"),
    "Load curve configurations from XML file");
  c.def("load_market_config", &OREConfig::loadMarketConfig, py::arg("path"),
    "Load TodaysMarket parameters from XML file");
  c.def("load_pricing_engine", &OREConfig::loadPricingEngine, py::arg("path"),
    "Load pricing engine configuration from XML file");
  c.def("load_sensitivity_config", [](OREConfig& cfg, const std::string& path,
                                       std::optional<py::list> risk_ids) {
    // Load sensitivity config
    cfg.loadSensitivityConfig(path);

    // Register user-provided risk IDs if supplied
    if (risk_ids) {
      std::map<std::string, int64_t> cpp_map;
      for (auto item : *risk_ids) {
        py::dict d = item.cast<py::dict>();
        std::string key = d["key"].cast<std::string>();
        int64_t idx = d["idx"].cast<int64_t>();
        cpp_map[key] = idx;
      }
      cfg.registerRiskIds(cpp_map);
    }
    // Note: buildRiskIds() is called automatically in build()
  }, py::arg("path"), py::arg("risk_ids") = py::none(),
    R"doc(
    Load sensitivity configuration with optional user-provided risk IDs.

    Risk IDs are built automatically when build() is called.

    Args:
        path: Path to sensitivity.xml file
        risk_ids: Optional list of {key, idx} dicts for user-provided risk ID mappings.
                  If supplied, these are registered before auto-allocating remaining IDs.

    Example:
        # Auto-allocate all risk IDs:
        config.load_sensitivity_config("Input/sensitivity.xml")
        config.build()

        # With user-provided risk IDs:
        config.load_sensitivity_config("Input/sensitivity.xml", risk_ids=[
            {"key": "DiscountCurve/EUR/5Y", "idx": 100},
            {"key": "FxSpot/EURUSD", "idx": 200}
        ])
        config.build()  # buildRiskIds() called here
    )doc");
  c.def("load_ibor_fallback_config", &OREConfig::loadIborFallbackConfig, py::arg("path"),
    "Load IBOR fallback configuration from XML file");
  c.def("load_ref_data", &OREConfig::loadRefData, py::arg("path"),
    "Load reference data from XML file");
  c.def("load_market_data", &OREConfig::loadMarketData,
    py::arg("market_data_path"), py::arg("fixings_path") = "",
    "Load market data and optionally fixings from CSV files");

  // Load all from ore.xml
  c.def("from_ore_xml", &OREConfig::fromOreXml, py::arg("path"),
    "Load all configurations from ore.xml master file");

  // Build
  c.def("build", &OREConfig::build,
    "Build TodaysMarket and EngineFactory from loaded configurations");
  c.def("is_built", &OREConfig::isBuilt,
    "Check if build() has been called");

  // Properties
  c.def_property_readonly("asof_date", [](const OREConfig& cfg) {
    return cfg.asOfDate();
  }, "Valuation date");
  c.def_property_readonly("base_currency", &OREConfig::baseCurrency,
    "Base currency");

  // Risk ID registry methods
  c.def("build_risk_ids", &OREConfig::buildRiskIds,
    R"doc(
    Build risk IDs from loaded sensitivity config.

    Parses the sensitivity configuration and registers all risk bucket IDs.
    Must be called after load_sensitivity_config().

    Risk ID format: {RiskType}/{Identifier}/{Bucket}
    Examples:
      - DiscountCurve/EUR/5Y
      - IndexCurve/EUR-EURIBOR-6M/10Y
      - FxSpot/USDEUR
      - SwaptionVol/EUR/5Y/10Y
    )doc");

  c.def("get_risk_id_count", &OREConfig::getRiskIdCount,
    "Get total number of registered risk IDs");

  c.def("get_all_risk_ids", [](const OREConfig& cfg) {
    auto ids = cfg.getAllRiskIds();
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, "Get all risk IDs as numpy array");

  c.def("get_all_risk_names", &OREConfig::getAllRiskNames,
    "Get all risk ID names as list of strings");

  c.def("get_risk_ids_by_type", [](const OREConfig& cfg, const std::string& riskType) {
    auto ids = cfg.getRiskIdsByType(riskType);
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, py::arg("risk_type"),
    "Get risk IDs filtered by type prefix (e.g., 'DiscountCurve', 'FxSpot')");

  c.def("get_risk_names_by_type", &OREConfig::getRiskNamesByType, py::arg("risk_type"),
    "Get risk ID names filtered by type prefix");

  c.def("get_risk_id", &OREConfig::getRiskId, py::arg("risk_name"),
    "Get or allocate numeric risk ID for a risk name");

  c.def("get_risk_name", &OREConfig::getRiskName, py::arg("risk_id"),
    "Get risk name by numeric ID");

  // User-provided risk ID registration
  c.def("register_risk_ids", [](OREConfig& cfg, py::dict risk_ids) {
    std::map<std::string, int64_t> cpp_map;
    for (auto item : risk_ids) {
      cpp_map[item.first.cast<std::string>()] = item.second.cast<int64_t>();
    }
    cfg.registerRiskIds(cpp_map);
  }, py::arg("risk_ids"),
    R"doc(
    Register user-provided risk IDs (key -> id mapping).

    Allows users to supply their own risk ID mappings instead of auto-allocation.
    Useful when risk IDs must match an external system.

    Args:
        risk_ids: Dict mapping risk name strings to numeric IDs

    Example:
        config.register_risk_ids({
            "DiscountCurve/EUR/5Y": 100,
            "DiscountCurve/EUR/10Y": 101,
            "FxSpot/EURUSD": 200
        })
    )doc");

  c.def("register_risk_ids_from_list", [](OREConfig& cfg, py::list risk_id_list) {
    std::map<std::string, int64_t> cpp_map;
    for (auto item : risk_id_list) {
      py::dict d = item.cast<py::dict>();
      std::string key = d["key"].cast<std::string>();
      int64_t idx = d["idx"].cast<int64_t>();
      cpp_map[key] = idx;
    }
    cfg.registerRiskIds(cpp_map);
  }, py::arg("risk_id_list"),
    R"doc(
    Register user-provided risk IDs from a list of {key, idx} dicts.

    Args:
        risk_id_list: List of dicts, each with 'key' (string) and 'idx' (int) fields

    Example:
        config.register_risk_ids_from_list([
            {"key": "DiscountCurve/EUR/5Y", "idx": 100},
            {"key": "DiscountCurve/EUR/10Y", "idx": 101},
            {"key": "FxSpot/EURUSD", "idx": 200}
        ])
    )doc");

  c.def("register_risk_id", &OREConfig::registerRiskId,
    py::arg("risk_name"), py::arg("risk_id"),
    "Register a single risk ID mapping");
}

// ═══════════════════════════════════════════════════════════════════════════
// AADCPricingWorker bindings
// ═══════════════════════════════════════════════════════════════════════════
{
  py::class_<AADCPricingWorker> c(m, "AADCPricingWorker",
    R"doc(
    Worker for AADC-based pricing and risk calculations.

    Manages AADC kernels for pricing trades and computing sensitivities.
    Supports aggregation scopes for grouping trades.

    Example:
        config = OREConfig()
        # ... configure and build ...

        worker = AADCPricingWorker(config)

        # Register aggregation scopes
        scope_id = worker.register_aggregation_scope("DESK_A")

        # Add trades
        trade_ids = worker.add_trades(portfolio_xml)

        # Assign trades to scopes
        worker.assign_trade_to_scope(trade_ids[0], scope_id)

        # Set market data and calculate
        worker.set_market_data(zero_rates)
        worker.calculate()

        # Get results
        prices = worker.get_prices()
    )doc");

  c.def(py::init<const QuantLib::ext::shared_ptr<OREConfig>&>(), py::arg("config"),
    "Create worker from OREConfig (config must be built)");

  // ─────────────────────────────────────────────────────────────────
  // Scope Management
  // ─────────────────────────────────────────────────────────────────
  c.def("register_aggregation_scope",
    py::overload_cast<const std::string&>(&AADCPricingWorker::registerAggregationScope),
    py::arg("scope_string_id"),
    "Register an aggregation scope (returns auto-allocated ID)");

  c.def("register_aggregation_scope_with_id", &AADCPricingWorker::registerAggregationScopeWithId,
    py::arg("scope_id"), py::arg("scope_string_id"),
    "Register an aggregation scope with user-provided ID");

  c.def("register_aggregation_scopes",
    py::overload_cast<const std::vector<std::string>&>(&AADCPricingWorker::registerAggregationScopes),
    py::arg("scope_string_ids"),
    "Register multiple aggregation scopes (returns auto-allocated IDs)");

  c.def("register_aggregation_scopes_with_ids", [](AADCPricingWorker& w, py::dict scope_ids) {
    std::map<std::string, int64_t> cpp_map;
    for (auto item : scope_ids) {
      cpp_map[item.first.cast<std::string>()] = item.second.cast<int64_t>();
    }
    w.registerAggregationScopesWithIds(cpp_map);
  }, py::arg("scope_ids"),
    "Register multiple scopes with user-provided IDs (dict: string_id -> numeric_id)");

  c.def("get_scope_id", &AADCPricingWorker::getScopeId, py::arg("scope_string_id"),
    "Get scope numeric ID by string ID (returns -1 if not found)");
  c.def("get_scope_string_id", &AADCPricingWorker::getScopeStringId, py::arg("scope_id"),
    "Get scope string ID by numeric ID");
  c.def("get_all_scope_ids", &AADCPricingWorker::getAllScopeIds,
    "Get all registered scope IDs");

  // ─────────────────────────────────────────────────────────────────
  // Trade Management (scopes are frozen at add time for performance)
  // ─────────────────────────────────────────────────────────────────

  // Default scope constant
  c.def_readonly_static("DEFAULT_SCOPE_ID", &AADCPricingWorker::DEFAULT_SCOPE_ID,
    "Default scope ID (always available, trades go here if no scope specified)");
  c.def("get_default_scope_id", &AADCPricingWorker::getDefaultScopeId,
    "Get the default scope ID");

  c.def("add_trades", [](AADCPricingWorker& w, const std::string& xml,
                          std::optional<py::array_t<int64_t>> scope_ids) {
    std::vector<int64_t> scope_vec;
    if (scope_ids) {
      auto s = scope_ids->unchecked<1>();
      scope_vec.resize(s.shape(0));
      for (py::ssize_t i = 0; i < s.shape(0); ++i) {
        scope_vec[i] = s(i);
      }
    }
    auto ids = w.addTrades(xml, scope_vec);
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, py::arg("trades_xml"), py::arg("scope_ids") = py::none(),
    "Add trades from XML, assign to scopes (frozen at add time). If scope_ids is None, uses DEFAULT scope. Returns trade IDs.");

  c.def("add_trades_from_file", [](AADCPricingWorker& w, const std::string& path,
                                    std::optional<py::array_t<int64_t>> scope_ids) {
    std::vector<int64_t> scope_vec;
    if (scope_ids) {
      auto s = scope_ids->unchecked<1>();
      scope_vec.resize(s.shape(0));
      for (py::ssize_t i = 0; i < s.shape(0); ++i) {
        scope_vec[i] = s(i);
      }
    }
    auto ids = w.addTradesFromFile(path, scope_vec);
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, py::arg("file_path"), py::arg("scope_ids") = py::none(),
    "Add trades from XML file, assign to scopes (frozen at add time). If scope_ids is None, uses DEFAULT scope. Returns trade IDs.");

  c.def("add_trades_with_ids", [](AADCPricingWorker& w, const std::string& xml,
                                   py::array_t<int64_t> trade_ids,
                                   std::optional<py::array_t<int64_t>> scope_ids) {
    auto t = trade_ids.unchecked<1>();
    std::vector<int64_t> trade_vec(t.shape(0));
    for (py::ssize_t i = 0; i < t.shape(0); ++i) {
      trade_vec[i] = t(i);
    }
    std::vector<int64_t> scope_vec;
    if (scope_ids) {
      auto s = scope_ids->unchecked<1>();
      scope_vec.resize(s.shape(0));
      for (py::ssize_t i = 0; i < s.shape(0); ++i) {
        scope_vec[i] = s(i);
      }
    }
    auto result_ids = w.addTradesWithIds(xml, trade_vec, scope_vec);
    py::array_t<int64_t> result(result_ids.size());
    auto res = result.mutable_unchecked<1>();
    for (size_t i = 0; i < result_ids.size(); ++i) {
      res(i) = result_ids[i];
    }
    return result;
  }, py::arg("trades_xml"), py::arg("trade_ids"), py::arg("scope_ids") = py::none(),
    "Add trades with user-provided trade IDs, assign to scopes (frozen). If scope_ids is None, uses DEFAULT scope. Returns trade IDs.");

  c.def("cancel_trades", [](AADCPricingWorker& w, py::array_t<int64_t> trade_ids) {
    auto r = trade_ids.unchecked<1>();
    std::vector<int64_t> ids_vec(r.shape(0));
    for (py::ssize_t i = 0; i < r.shape(0); ++i) {
      ids_vec[i] = r(i);
    }
    w.cancelTrades(ids_vec);
  }, py::arg("trade_ids"),
    "Cancel trades (set weight to 0)");

  c.def("restore_trades", [](AADCPricingWorker& w, py::array_t<int64_t> trade_ids) {
    auto r = trade_ids.unchecked<1>();
    std::vector<int64_t> ids_vec(r.shape(0));
    for (py::ssize_t i = 0; i < r.shape(0); ++i) {
      ids_vec[i] = r(i);
    }
    w.restoreTrades(ids_vec);
  }, py::arg("trade_ids"),
    "Restore cancelled trades");

  c.def("set_trade_weight", &AADCPricingWorker::setTradeWeight,
    py::arg("trade_id"), py::arg("weight"),
    "Set trade weight (0 = cancelled)");

  c.def("get_active_trade_ids", [](const AADCPricingWorker& w) {
    auto ids = w.getActiveTradeIds();
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, "Get all active (non-cancelled) trade IDs");

  c.def("get_all_trade_ids", [](const AADCPricingWorker& w) {
    auto ids = w.getAllTradeIds();
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, "Get all trade IDs (including cancelled)");

  c.def("get_trade_string_id", &AADCPricingWorker::getTradeStringId, py::arg("trade_id"),
    "Get trade string ID by numeric ID");
  c.def("get_trade_id", &AADCPricingWorker::getTradeId, py::arg("string_id"),
    "Get trade numeric ID by string ID (returns -1 if not found)");
  c.def("is_trade_cancelled", &AADCPricingWorker::isTradeCancelled, py::arg("trade_id"),
    "Check if trade is cancelled");

  // ─────────────────────────────────────────────────────────────────
  // Trade-Scope Query (read-only, scopes are frozen at add time)
  // ─────────────────────────────────────────────────────────────────
  c.def("get_trades_in_scope", [](const AADCPricingWorker& w, int64_t scope_id) {
    auto ids = w.getTradesInScope(scope_id);
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, py::arg("scope_id"),
    "Get trades in a scope");

  c.def("get_scopes_for_trade", [](const AADCPricingWorker& w, int64_t trade_id) {
    auto ids = w.getScopesForTrade(trade_id);
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, py::arg("trade_id"),
    "Get scopes containing a trade");

  // ─────────────────────────────────────────────────────────────────
  // Market Data Management
  // ─────────────────────────────────────────────────────────────────
  c.def("get_market_input_ids", [](const AADCPricingWorker& w) {
    auto ids = w.getMarketInputIds();
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, "Get all market input IDs (numpy int64 array)");

  c.def("get_market_input_count", &AADCPricingWorker::getMarketInputCount,
    "Get number of market inputs");

  c.def("get_market_input_name", &AADCPricingWorker::getMarketInputName, py::arg("input_id"),
    "Get market input string name by numeric ID");

  c.def("get_market_input_types", [](const AADCPricingWorker& w) {
    const auto& types = w.getMarketInputTypes();
    std::vector<int> result;
    result.reserve(types.size());
    for (const auto& t : types) {
      result.push_back(static_cast<int>(t));
    }
    return result;
  }, "Get market input types (0=DiscountFactor, 1=Quote, 2=Fixing)");
  c.def("get_market_input_id", &AADCPricingWorker::getMarketInputId, py::arg("name"),
    "Get market input numeric ID by string name (returns -1 if not found)");

  // ─────────────────────────────────────────────────────────────────
  // Market Input Registration
  // ─────────────────────────────────────────────────────────────────
  c.def("register_market_input", &AADCPricingWorker::registerMarketInput, py::arg("name"),
    "Register a market input with auto-allocated ID. Returns the allocated ID.");

  c.def("register_market_input_with_id", &AADCPricingWorker::registerMarketInputWithId,
    py::arg("name"), py::arg("input_id"),
    "Register a market input with user-provided ID.");

  c.def("register_market_inputs", [](AADCPricingWorker& w, const std::vector<std::string>& names) {
    auto ids = w.registerMarketInputs(names);
    py::array_t<int64_t> result(ids.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < ids.size(); ++i) {
      r(i) = ids[i];
    }
    return result;
  }, py::arg("names"),
    "Bulk register market inputs with auto-allocated IDs. Returns numpy array of IDs.");

  c.def("register_market_inputs_with_ids", [](AADCPricingWorker& w,
                                               const std::vector<std::string>& names,
                                               py::array_t<int64_t> input_ids) {
    auto ids = input_ids.unchecked<1>();
    std::vector<int64_t> ids_vec(ids.shape(0));
    for (py::ssize_t i = 0; i < ids.shape(0); ++i) {
      ids_vec[i] = ids(i);
    }
    w.registerMarketInputsWithIds(names, ids_vec);
  }, py::arg("names"), py::arg("input_ids"),
    "Bulk register market inputs with user-provided IDs.");

  c.def("set_allow_unregistered_market_inputs", &AADCPricingWorker::setAllowUnregisteredMarketInputs,
    py::arg("allow"),
    "If True, unregistered inputs discovered during kernel recording get auto-allocated IDs. "
    "If False (default), throws error on unregistered inputs.");

  c.def("get_allow_unregistered_market_inputs", &AADCPricingWorker::getAllowUnregisteredMarketInputs,
    "Check if unregistered market inputs are allowed.");

  // ─────────────────────────────────────────────────────────────────
  // Market Data Setters/Getters
  // ─────────────────────────────────────────────────────────────────
  c.def("set_market_data", [](AADCPricingWorker& w, py::array_t<double> values) {
    auto r = values.unchecked<1>();
    std::vector<double> values_vec(r.shape(0));
    for (py::ssize_t i = 0; i < r.shape(0); ++i) {
      values_vec[i] = r(i);
    }
    w.setMarketData(values_vec);
  }, py::arg("values"),
    "Set all market data values (same order as get_market_input_ids()). "
    "For DiscountFactor inputs: value is zero rate (converted to DF via exp(-r*t)). "
    "For Quote/Fixing inputs: value is raw (FX rate, volatility, fixing).");

  c.def("update_market_data", [](AADCPricingWorker& w,
                                  py::array_t<int64_t> input_ids,
                                  py::array_t<double> values) {
    auto ids = input_ids.unchecked<1>();
    auto vals = values.unchecked<1>();
    std::vector<int64_t> ids_vec(ids.shape(0));
    std::vector<double> values_vec(vals.shape(0));
    for (py::ssize_t i = 0; i < ids.shape(0); ++i) {
      ids_vec[i] = ids(i);
    }
    for (py::ssize_t i = 0; i < vals.shape(0); ++i) {
      values_vec[i] = vals(i);
    }
    w.updateMarketData(ids_vec, values_vec);
  }, py::arg("input_ids"), py::arg("values"),
    "Update specific market data points. Interpretation depends on input type.");

  c.def("get_market_data", [](const AADCPricingWorker& w) {
    auto data = w.getMarketData();
    py::array_t<double> result(data.size());
    auto r = result.mutable_unchecked<1>();
    for (size_t i = 0; i < data.size(); ++i) {
      r(i) = data[i];
    }
    return result;
  }, "Get all current market data values (zero rates for DFs, raw for quotes/fixings)");

  c.def("is_market_data_dirty", &AADCPricingWorker::isMarketDataDirty,
    "Check if market data has changed since last calculate()");

  // ─────────────────────────────────────────────────────────────────
  // Calculation
  // ─────────────────────────────────────────────────────────────────
  c.def("calculate", &AADCPricingWorker::calculate,
    "Run forward pricing calculation");

  // ─────────────────────────────────────────────────────────────────
  // Price Results
  // ─────────────────────────────────────────────────────────────────
  c.def("get_prices", [](const AADCPricingWorker& w) {
    auto prices = w.getPrices();
    py::dict result;
    for (const auto& [id, npv] : prices) {
      result[py::int_(id)] = npv;
    }
    return result;
  }, "Get all trade prices (dict: trade_id -> npv)");

  c.def("get_price", &AADCPricingWorker::getPrice, py::arg("trade_id"),
    "Get single trade price");

  c.def("get_price_by_scope", &AADCPricingWorker::getPriceByScope, py::arg("scope_id"),
    "Get aggregated price for a scope");

  c.def("get_prices_by_scope", [](const AADCPricingWorker& w) {
    auto prices = w.getPricesByScope();
    py::dict result;
    for (const auto& [id, npv] : prices) {
      result[py::int_(id)] = npv;
    }
    return result;
  }, "Get aggregated prices for all scopes (dict: scope_id -> npv)");

  // ─────────────────────────────────────────────────────────────────
  // Kernel Access
  // ─────────────────────────────────────────────────────────────────
  c.def("num_kernels", &AADCPricingWorker::numKernels,
    "Get number of recorded kernels");

  c.def("get_kernel", &AADCPricingWorker::getKernel, py::arg("index"),
    "Get kernel by index");

  c.def("get_kernels", &AADCPricingWorker::getKernels,
    "Get all kernels");

  // ─────────────────────────────────────────────────────────────────
  // Statistics
  // ─────────────────────────────────────────────────────────────────
  c.def("total_trade_count", &AADCPricingWorker::totalTradeCount,
    "Get total number of trades (including cancelled)");
  c.def("active_trade_count", &AADCPricingWorker::activeTradeCount,
    "Get number of active trades");
  c.def("scope_count", &AADCPricingWorker::scopeCount,
    "Get number of registered scopes");
}

// #endif
}
