/*
 * Python bindings for AADC Live Risk - Mock + ORE Workers
 *
 * Exposes both AADCMockPricingWorker and AADCPricingWorker (ORE) with
 * identical Python API via a shared template binder. Same module guarantees
 * API parity between mock and ORE workers.
 */

// Skip icomplex.h - it has ibool/bool conversion issues with AADC_ALLOW_TO_PASSIVE_BOOL
// and the Python bindings don't use complex<idouble>
#define CAAD_COMPLEXIDOUBLE_H

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/numpy.h>
#include <pybind11/eval.h>

// pybind11 type_caster for idouble (AADC active Real type)
#include <aadc/idouble.h>
namespace pybind11 { namespace detail {
template <>
struct type_caster<idouble> : public type_caster_base<idouble> {};
}} // namespace pybind11::detail

// Mock worker
#include "AADCMockPricingWorker.hpp"
#include "MockConfig.hpp"

// ORE worker
#include "AADCPricingWorker.hpp"
#include "OREConfig.hpp"
#include <orea/app/initbuilders.hpp>

// Common
#include "../core/ResultStorage.hpp"

#ifdef BUILD_HAZELCAST
#include "../core/HazelcastResultStorage.hpp"
#endif

namespace py = pybind11;
using namespace aadc_liverisk;
using namespace aadc_liverisk::mock;

// ═══════════════════════════════════════════════════════════════════════════
// Numpy conversion helpers
// ═══════════════════════════════════════════════════════════════════════════

static py::array_t<double> to_numpy(const std::vector<double>& v) {
    py::array_t<double> arr(static_cast<py::ssize_t>(v.size()));
    std::memcpy(arr.mutable_data(), v.data(), v.size() * sizeof(double));
    return arr;
}

static std::vector<double> from_numpy_double(py::array_t<double> arr) {
    auto buf = arr.request();
    auto* ptr = static_cast<double*>(buf.ptr);
    return std::vector<double>(ptr, ptr + buf.size);
}

template<typename IdT>
static py::array_t<int64_t> ids_to_raw_numpy(const std::vector<IdT>& v) {
    py::array_t<int64_t> arr(static_cast<py::ssize_t>(v.size()));
    auto* ptr = arr.mutable_data();
    for (size_t i = 0; i < v.size(); ++i)
        ptr[i] = v[i].value;
    return arr;
}

template<typename IdT>
static py::object ids_to_numpy(const std::vector<IdT>& v, const py::object& array_cls) {
    return py::object(ids_to_raw_numpy(v)).attr("view")(array_cls);
}

template<typename IdT>
static std::vector<IdT> ids_from_numpy(py::array_t<int64_t> arr) {
    auto buf = arr.request();
    auto* ptr = static_cast<int64_t*>(buf.ptr);
    std::vector<IdT> result;
    result.reserve(static_cast<size_t>(buf.size));
    for (py::ssize_t i = 0; i < buf.size; ++i)
        result.emplace_back(IdT(ptr[i]));
    return result;
}

static py::object make_id_array_class(py::module_& m, const char* name, const char* doc) {
    py::dict ns;
    std::string code = std::string(
        "import numpy as np\n"
        "class ") + name + "(np.ndarray):\n"
        "    \"\"\"" + doc + "\"\"\"\n"
        "    def __new__(cls, data=None):\n"
        "        if data is None:\n"
        "            return np.array([], dtype=np.int64).view(cls)\n"
        "        return np.asarray(data, dtype=np.int64).view(cls)\n"
        "    def __array_finalize__(self, obj): pass\n"
        "    def __repr__(self):\n"
        "        return '" + name + "(' + np.array(self).__repr__() + ')'\n";
    py::exec(code.c_str(), ns);
    auto cls = ns[name];
    m.attr(name) = cls;
    return cls;
}

// ═══════════════════════════════════════════════════════════════════════════
// Template binder: binds worker API for any AADCPricingWorkerT instantiation
// ═══════════════════════════════════════════════════════════════════════════

template<typename Worker, typename ConfigT>
void bind_worker(py::module_& m, const char* workerName,
                 const py::object& TradeIdArray, const py::object& ScopeIdArray,
                 const py::object& MarketInputIdArray,
                 const py::object& SensitivityIdArray, const py::object& BucketIdArray) {

    py::class_<Worker>(m, workerName)
        .def(py::init<const std::shared_ptr<ConfigT>&>())

        // Scope management
        .def("register_aggregation_scope", &Worker::registerAggregationScope)
        .def("get_scope_id", &Worker::getScopeId)
        .def("get_scope_string_id", &Worker::getScopeStringId)
        .def("get_all_scope_ids", [ScopeIdArray](const Worker& w) {
            return ids_to_numpy<ScopeId>(w.getAllScopeIds(), ScopeIdArray);
        })
        .def("get_default_scope_id", &Worker::getDefaultScopeId)

        // Trade management
        .def("add_trades", [TradeIdArray](Worker& w, const std::string& data, py::object scope_ids) {
            std::vector<ScopeId> sids;
            if (!scope_ids.is_none()) {
                if (py::isinstance<py::array>(scope_ids))
                    sids = ids_from_numpy<ScopeId>(scope_ids.cast<py::array_t<int64_t>>());
                else
                    sids = scope_ids.cast<std::vector<ScopeId>>();
            }
            return ids_to_numpy<TradeId>(w.addTrades(data, sids), TradeIdArray);
        }, py::arg("trades_data"), py::arg("scope_ids") = py::none())

        .def("add_trades_with_ids", [TradeIdArray](Worker& w, const std::string& data,
                                        py::array_t<int64_t> trade_ids,
                                        py::object scope_ids) {
            auto tids = ids_from_numpy<TradeId>(trade_ids);
            std::vector<ScopeId> sids;
            if (!scope_ids.is_none()) {
                if (py::isinstance<py::array>(scope_ids))
                    sids = ids_from_numpy<ScopeId>(scope_ids.cast<py::array_t<int64_t>>());
                else
                    sids = scope_ids.cast<std::vector<ScopeId>>();
            }
            return ids_to_numpy<TradeId>(w.addTradesWithIds(data, tids, sids), TradeIdArray);
        }, py::arg("trades_data"), py::arg("trade_ids"), py::arg("scope_ids") = py::none())

        .def("cancel_trades", [](Worker& w, py::array_t<int64_t> ids) {
            w.cancelTrades(ids_from_numpy<TradeId>(ids));
        })
        .def("restore_trades", [](Worker& w, py::array_t<int64_t> ids) {
            w.restoreTrades(ids_from_numpy<TradeId>(ids));
        })
        .def("set_trade_weight", &Worker::setTradeWeight)
        .def("get_active_trade_ids", [TradeIdArray](const Worker& w) {
            return ids_to_numpy<TradeId>(w.getActiveTradeIds(), TradeIdArray);
        })
        .def("get_all_trade_ids", [TradeIdArray](const Worker& w) {
            return ids_to_numpy<TradeId>(w.getAllTradeIds(), TradeIdArray);
        })
        .def("get_trade_string_id", &Worker::getTradeStringId)
        .def("get_trade_id", &Worker::getTradeId)
        .def("is_trade_cancelled", &Worker::isTradeCancelled)

        // Trade-Scope
        .def("get_trades_in_scope", [TradeIdArray](const Worker& w, ScopeId sid) {
            return ids_to_numpy<TradeId>(w.getTradesInScope(sid), TradeIdArray);
        })
        .def("get_scopes_for_trade", [ScopeIdArray](const Worker& w, TradeId tid) {
            return ids_to_numpy<ScopeId>(w.getScopesForTrade(tid), ScopeIdArray);
        })

        // Market data
        .def("set_market_data", [](Worker& w, py::array_t<double> vals) {
            w.setMarketData(from_numpy_double(vals));
        })
        .def("update_market_data", [](Worker& w, py::array_t<int64_t> ids, py::array_t<double> vals) {
            w.updateMarketData(ids_from_numpy<MarketInputId>(ids), from_numpy_double(vals));
        })
        .def("get_market_data", [](const Worker& w) {
            return to_numpy(w.getMarketData());
        })
        .def("get_market_input_count", &Worker::getMarketInputCount)
        .def("get_market_input_ids", [MarketInputIdArray](const Worker& w) {
            return ids_to_numpy<MarketInputId>(w.getMarketInputIds(), MarketInputIdArray);
        })
        .def("get_market_input_name", &Worker::getMarketInputName)
        .def("get_market_input_id", &Worker::getMarketInputId)
        .def("get_market_input_types", [](const Worker& w) {
            return w.getMarketInputTypes();
        })
        .def("is_market_data_dirty", &Worker::isMarketDataDirty)

        // Market input registration
        .def("register_market_input_with_id", [](Worker& w, const std::string& name, int64_t id) {
            w.registerMarketInputWithId(name, MarketInputId(id));
        })
        .def("register_market_inputs_with_ids", [](Worker& w, const std::vector<std::string>& names,
                                                    py::array_t<int64_t> ids) {
            w.registerMarketInputsWithIds(names, ids_from_numpy<MarketInputId>(ids));
        })
        .def("get_allow_unregistered_market_inputs", &Worker::getAllowUnregisteredMarketInputs)
        .def("set_allow_unregistered_market_inputs", &Worker::setAllowUnregisteredMarketInputs)

        // Sensitivity registration
        .def("register_sensitivity", &Worker::registerSensitivity)
        .def("register_sensitivity_with_id", &Worker::registerSensitivityWithId)
        .def("set_allow_unregistered_sensitivities", &Worker::setAllowUnregisteredSensitivities)
        .def("register_bucket", &Worker::registerBucket)
        .def("register_bucket_with_id", &Worker::registerBucketWithId)
        .def("map_sensitivity_to_bucket",
             static_cast<void (Worker::*)(SensitivityId, BucketId)>(&Worker::mapSensitivityToBucket))
        .def("map_sensitivity_to_bucket_by_name",
             static_cast<void (Worker::*)(const std::string&, const std::string&)>(&Worker::mapSensitivityToBucket))

        // Sensitivity queries
        .def("get_sensitivity_id", &Worker::getSensitivityId)
        .def("get_sensitivity_name", &Worker::getSensitivityName)
        .def("get_bucket_name", &Worker::getBucketName)
        .def("sensitivity_count", &Worker::sensitivityCount)
        .def("bucket_count", &Worker::bucketCount)
        .def("get_all_sensitivity_ids", [SensitivityIdArray](const Worker& w) {
            return ids_to_numpy<SensitivityId>(w.getAllSensitivityIds(), SensitivityIdArray);
        })
        .def("get_all_bucket_ids", [BucketIdArray](const Worker& w) {
            return ids_to_numpy<BucketId>(w.getAllBucketIds(), BucketIdArray);
        })
        .def("get_sensitivity_market_input_id", &Worker::getSensitivityMarketInputId)
        .def("get_buckets_for_sensitivity", [BucketIdArray](const Worker& w, SensitivityId sid) {
            return ids_to_numpy<BucketId>(w.getBucketsForSensitivity(sid), BucketIdArray);
        })
        .def("get_sensitivities_in_bucket", [SensitivityIdArray](const Worker& w, BucketId bid) {
            return ids_to_numpy<SensitivityId>(w.getSensitivitiesInBucket(bid), SensitivityIdArray);
        })

        // Calculate
        .def("calculate", &Worker::calculate,
             py::arg("options") = CalculateOptions{})

        // Price results
        .def("get_price", &Worker::getPrice)
        .def("get_prices", [](const Worker& w) {
            return to_numpy(w.getPrices());
        })
        .def("get_prices_for", [](const Worker& w, py::array_t<int64_t> ids) {
            return to_numpy(w.getPrices(ids_from_numpy<TradeId>(ids)));
        })
        .def("get_price_by_scope", &Worker::getPriceByScope)
        .def("get_prices_by_scope", [](const Worker& w) {
            return to_numpy(w.getPricesByScope());
        })

        // Scope-level risk
        .def("get_sensitivity_ids_for_scope", [SensitivityIdArray](const Worker& w, ScopeId sid) {
            return ids_to_numpy<SensitivityId>(w.getSensitivityIdsForScope(sid), SensitivityIdArray);
        })
        .def("get_scope_sensitivity_values", [](const Worker& w, ScopeId sid) {
            return to_numpy(w.getScopeSensitivityValues(sid));
        })
        .def("get_scope_bucket_ids", [BucketIdArray](const Worker& w, ScopeId sid) {
            return ids_to_numpy<BucketId>(w.getScopeBucketIds(sid), BucketIdArray);
        })
        .def("get_scope_bucket_values", [](const Worker& w, ScopeId sid) {
            return to_numpy(w.getScopeBucketValues(sid));
        })

        // Trade-level risk
        .def("get_sensitivity_ids_for_trade", [SensitivityIdArray](const Worker& w, TradeId tid) {
            return ids_to_numpy<SensitivityId>(w.getSensitivityIdsForTrade(tid), SensitivityIdArray);
        })
        .def("get_trade_sensitivity_values", [](const Worker& w, TradeId tid) {
            return to_numpy(w.getTradeSensitivityValues(tid));
        })
        .def("get_trade_bucket_ids", [BucketIdArray](const Worker& w, TradeId tid) {
            return ids_to_numpy<BucketId>(w.getTradeBucketIds(tid), BucketIdArray);
        })
        .def("get_trade_bucket_values", [](const Worker& w, TradeId tid) {
            return to_numpy(w.getTradeBucketValues(tid));
        })

        // Result storage
        .def("set_result_storage", &Worker::setResultStorage)
        .def("get_result_storage", &Worker::getResultStorage)
        .def("store_results", &Worker::storeResults)

        // Stats
        .def("total_trade_count", &Worker::totalTradeCount)
        .def("active_trade_count", &Worker::activeTradeCount)
        .def("num_kernels", &Worker::numKernels)
        .def("scope_count", &Worker::scopeCount);
}

// ═══════════════════════════════════════════════════════════════════════════
// Module definition
// ═══════════════════════════════════════════════════════════════════════════

PYBIND11_MODULE(aadc_ore_pricing, m) {
    m.doc() = "AADC Live Risk Python bindings - Mock + ORE Workers";

    // ORE builders init (registers trade/leg builders)
    ore::analytics::initBuilders();

    // ═══════════════════════════════════════════════════════════════════
    // Strong ID types (scalar)
    // ═══════════════════════════════════════════════════════════════════

    py::class_<TradeId>(m, "TradeId")
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &TradeId::value)
        .def("__repr__", [](const TradeId& id) {
            return "TradeId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &TradeId::operator==)
        .def("__ne__", &TradeId::operator!=)
        .def("__lt__", &TradeId::operator<)
        .def("__hash__", [](const TradeId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<ScopeId>(m, "ScopeId")
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &ScopeId::value)
        .def("__repr__", [](const ScopeId& id) {
            return "ScopeId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &ScopeId::operator==)
        .def("__ne__", &ScopeId::operator!=)
        .def("__lt__", &ScopeId::operator<)
        .def("__hash__", [](const ScopeId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<MarketInputId>(m, "MarketInputId")
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &MarketInputId::value)
        .def("__repr__", [](const MarketInputId& id) {
            return "MarketInputId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &MarketInputId::operator==)
        .def("__ne__", &MarketInputId::operator!=)
        .def("__lt__", &MarketInputId::operator<)
        .def("__hash__", [](const MarketInputId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<SensitivityId>(m, "SensitivityId")
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &SensitivityId::value)
        .def("__repr__", [](const SensitivityId& id) {
            return "SensitivityId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &SensitivityId::operator==)
        .def("__ne__", &SensitivityId::operator!=)
        .def("__lt__", &SensitivityId::operator<)
        .def("__hash__", [](const SensitivityId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<BucketId>(m, "BucketId")
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &BucketId::value)
        .def("__repr__", [](const BucketId& id) {
            return "BucketId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &BucketId::operator==)
        .def("__ne__", &BucketId::operator!=)
        .def("__lt__", &BucketId::operator<)
        .def("__hash__", [](const BucketId& id) { return std::hash<int64_t>{}(id.value); });

    // ═══════════════════════════════════════════════════════════════════
    // Typed ID array classes (numpy ndarray subclasses)
    // ═══════════════════════════════════════════════════════════════════

    auto TradeIdArray = make_id_array_class(m, "TradeIdArray",
        "Numpy array of TradeId values (int64).");
    auto ScopeIdArray = make_id_array_class(m, "ScopeIdArray",
        "Numpy array of ScopeId values (int64).");
    auto MarketInputIdArray = make_id_array_class(m, "MarketInputIdArray",
        "Numpy array of MarketInputId values (int64).");
    auto SensitivityIdArray = make_id_array_class(m, "SensitivityIdArray",
        "Numpy array of SensitivityId values (int64).");
    auto BucketIdArray = make_id_array_class(m, "BucketIdArray",
        "Numpy array of BucketId values (int64).");

    // ═══════════════════════════════════════════════════════════════════
    // Enums
    // ═══════════════════════════════════════════════════════════════════

    py::enum_<MarketInputType>(m, "MarketInputType")
        .value("DiscountFactor", MarketInputType::DiscountFactor)
        .value("Quote", MarketInputType::Quote)
        .value("Fixing", MarketInputType::Fixing);

    // ═══════════════════════════════════════════════════════════════════
    // CalculateOptions
    // ═══════════════════════════════════════════════════════════════════

    py::class_<CalculateOptions>(m, "CalculateOptions")
        .def(py::init<>())
        .def_readwrite("compute_risk", &CalculateOptions::computeRisk)
        .def_readwrite("trade_level_risk", &CalculateOptions::tradeLevelRisk)
        .def_readwrite("trade_level", &CalculateOptions::tradeLevel)
        .def_readwrite("store_sensitivities", &CalculateOptions::storeSensitivities)
        .def_readwrite("calculation_id", &CalculateOptions::calculationId)
        .def_property("scope_ids",
            [ScopeIdArray](const CalculateOptions& o) {
                return ids_to_numpy<ScopeId>(o.scopeIds, ScopeIdArray);
            },
            [](CalculateOptions& o, py::object val) {
                if (py::isinstance<py::array>(val)) {
                    o.scopeIds = ids_from_numpy<ScopeId>(val.cast<py::array_t<int64_t>>());
                } else {
                    o.scopeIds = val.cast<std::vector<ScopeId>>();
                }
            });

    // ═══════════════════════════════════════════════════════════════════
    // MockConfig
    // ═══════════════════════════════════════════════════════════════════

    py::class_<MockConfig, std::shared_ptr<MockConfig>>(m, "MockConfig")
        .def(py::init<>())
        .def("build", &MockConfig::build)
        .def("is_built", &MockConfig::isBuilt);

    // ═══════════════════════════════════════════════════════════════════
    // OREConfig
    // ═══════════════════════════════════════════════════════════════════

    using OREConfig = ore::analytics::OREConfig;

    py::class_<OREConfig, std::shared_ptr<OREConfig>>(m, "OREConfig")
        .def(py::init<>())
        .def_property_readonly("asof_date", [](const OREConfig& c) -> std::string {
            auto d = c.asOfDate();
            if (d == QuantLib::Date()) return "";
            char buf[11];
            snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                     d.year(), static_cast<int>(d.month()), d.dayOfMonth());
            return std::string(buf);
        })
        .def_property_readonly("base_currency", &OREConfig::baseCurrency)
        .def("get_risk_id", &OREConfig::getRiskId)
        .def("from_ore_xml", &OREConfig::fromOreXml)
        .def("load_market_config", &OREConfig::loadMarketConfig)
        .def("load_market_config_from_string", &OREConfig::loadMarketConfigFromString)
        .def("load_curve_config", &OREConfig::loadCurveConfig)
        .def("load_curve_config_from_string", &OREConfig::loadCurveConfigFromString)
        .def("load_conventions", &OREConfig::loadConventions)
        .def("load_conventions_from_string", &OREConfig::loadConventionsFromString)
        .def("load_pricing_engine", &OREConfig::loadPricingEngine)
        .def("load_pricing_engine_from_string", &OREConfig::loadPricingEngineFromString)
        .def("load_sensitivity_config", &OREConfig::loadSensitivityConfig)
        .def("load_sensitivity_config_from_string", &OREConfig::loadSensitivityConfigFromString)
        .def("load_ibor_fallback_config", &OREConfig::loadIborFallbackConfig)
        .def("load_ibor_fallback_config_from_string", &OREConfig::loadIborFallbackConfigFromString)
        .def("load_ref_data", &OREConfig::loadRefData)
        .def("load_ref_data_from_string", &OREConfig::loadRefDataFromString)
        .def("load_market_data", &OREConfig::loadMarketData,
             py::arg("market_data_path"), py::arg("fixings_path") = "")
        .def("set_as_of_date", py::overload_cast<const std::string&>(&OREConfig::setAsOfDate))
        .def("set_base_currency", &OREConfig::setBaseCurrency)
        .def("build", &OREConfig::build)
        .def("is_built", &OREConfig::isBuilt)
        .def("build_risk_ids", &OREConfig::buildRiskIds)
        .def("get_risk_id_count", &OREConfig::getRiskIdCount)
        .def("get_all_risk_names", &OREConfig::getAllRiskNames)
        .def("get_risk_ids_by_type", &OREConfig::getRiskIdsByType)
        .def("get_risk_names_by_type", &OREConfig::getRiskNamesByType)
        .def("register_risk_id", &OREConfig::registerRiskId)
        .def("register_risk_ids", &OREConfig::registerRiskIds);

    // ═══════════════════════════════════════════════════════════════════
    // AADCMockPricingWorker (same API as ORE worker)
    // ═══════════════════════════════════════════════════════════════════

    bind_worker<AADCMockPricingWorker, MockConfig>(
        m, "AADCMockPricingWorker",
        TradeIdArray, ScopeIdArray, MarketInputIdArray, SensitivityIdArray, BucketIdArray);

    // ═══════════════════════════════════════════════════════════════════
    // AADCPricingWorker (ORE worker - same API as mock)
    // ═══════════════════════════════════════════════════════════════════

    bind_worker<ore::analytics::AADCPricingWorker, OREConfig>(
        m, "AADCPricingWorker",
        TradeIdArray, ScopeIdArray, MarketInputIdArray, SensitivityIdArray, BucketIdArray);

    // ═══════════════════════════════════════════════════════════════════
    // ResultStorage (abstract base)
    // ═══════════════════════════════════════════════════════════════════

    py::class_<ResultStorage, std::shared_ptr<ResultStorage>>(m, "ResultStorage")
        .def("begin_store", &ResultStorage::beginStore)
        .def("end_store", &ResultStorage::endStore);

    // ═══════════════════════════════════════════════════════════════════
    // InMemoryResultStorage
    // ═══════════════════════════════════════════════════════════════════

    py::class_<InMemoryResultStorage, ResultStorage, std::shared_ptr<InMemoryResultStorage>>(m, "InMemoryResultStorage")
        .def(py::init<>())

        .def("get_calculation_id", &InMemoryResultStorage::getCalculationId)

        .def("get_scope_npv", &InMemoryResultStorage::getScopeNpv)
        .def("get_scope_bucket_ids", [BucketIdArray](const InMemoryResultStorage& s, ScopeId sid) {
            return ids_to_numpy<BucketId>(s.getScopeBucketIds(sid), BucketIdArray);
        })
        .def("get_scope_bucket_values", [](const InMemoryResultStorage& s, ScopeId sid) {
            return to_numpy(s.getScopeBucketValues(sid));
        })
        .def("has_scope_sensitivities", &InMemoryResultStorage::hasScopeSensitivities)
        .def("get_scope_sensitivity_ids", [SensitivityIdArray](const InMemoryResultStorage& s, ScopeId sid) {
            return ids_to_numpy<SensitivityId>(s.getScopeSensitivityIds(sid), SensitivityIdArray);
        })
        .def("get_scope_sensitivity_values", [](const InMemoryResultStorage& s, ScopeId sid) {
            return to_numpy(s.getScopeSensitivityValues(sid));
        })

        .def("get_trade_pack_ids", [](const InMemoryResultStorage& s) {
            return py::array_t<int64_t>(py::cast(s.getTradePackIds()));
        })
        .def("get_trade_ids", [TradeIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<TradeId>(s.getTradeIds(packId), TradeIdArray);
        })
        .def("get_trade_npvs", [](const InMemoryResultStorage& s, int64_t packId) {
            return to_numpy(s.getTradeNpvs(packId));
        })
        .def("get_trade_bucket_ids", [BucketIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<BucketId>(s.getTradeBucketIds(packId), BucketIdArray);
        })
        .def("get_trade_bucketed_sensitivities", [](const InMemoryResultStorage& s, int64_t packId) {
            return to_numpy(s.getTradeBucketedSensitivities(packId));
        })
        .def("get_trade_bucketed_sensitivity_cols", &InMemoryResultStorage::getTradeBucketedSensitivityCols)
        .def("has_trade_sensitivities", &InMemoryResultStorage::hasTradeSensitivities)
        .def("get_trade_sensitivity_ids", [SensitivityIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<SensitivityId>(s.getTradeSensitivityIds(packId), SensitivityIdArray);
        })
        .def("get_trade_sensitivities", [](const InMemoryResultStorage& s, int64_t packId) {
            return to_numpy(s.getTradeSensitivities(packId));
        })

        .def("get_registered_pack_ids", [](const InMemoryResultStorage& s) {
            return py::array_t<int64_t>(py::cast(s.getRegisteredPackIds()));
        })
        .def("get_registered_pack_trade_ids", [TradeIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<TradeId>(s.getRegisteredPackTradeIds(packId), TradeIdArray);
        })
        .def("get_trade_pack_id", &InMemoryResultStorage::getTradePackId)
        .def("get_trade_index_in_pack", &InMemoryResultStorage::getTradeIndexInPack)

        .def("get_stored_scope_ids", [ScopeIdArray](const InMemoryResultStorage& s) {
            return ids_to_numpy<ScopeId>(s.getStoredScopeIds(), ScopeIdArray);
        });

#ifdef BUILD_HAZELCAST
    py::class_<HazelcastResultStorage::Config>(m, "HazelcastConfig")
        .def(py::init<>())
        .def_readwrite("cluster_name", &HazelcastResultStorage::Config::clusterName)
        .def_readwrite("address", &HazelcastResultStorage::Config::address)
        .def_readwrite("port", &HazelcastResultStorage::Config::port)
        .def_readwrite("map_name", &HazelcastResultStorage::Config::mapName);

    py::class_<HazelcastResultStorage, ResultStorage, std::shared_ptr<HazelcastResultStorage>>(m, "HazelcastResultStorage")
        .def(py::init<const HazelcastResultStorage::Config&>());
#endif
}
