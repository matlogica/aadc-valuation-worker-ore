# Python bindings for AADC Valuation Worker - ORE backend

if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|i.86)$")
    set(AADC_AVX2_FLAG -mavx2)
else()
    # X86-ONLY. Set for every non-MSVC compiler, this stopped the build dead at
    # the first QuantLib source file on Apple Silicon: clang rejects the flag
    # outright ("unsupported option '-mavx2' for target 'arm64-apple-darwin'").
    # aadc-ng is architecture-aware by itself; only this flag was not.
    set(AADC_AVX2_FLAG "")
endif()

pybind11_add_module(aadc_ore_pricing pyaadc_ore_worker.cpp)

target_link_libraries(aadc_ore_pricing PRIVATE
    aadc_valuation_ore    # ORE worker + (transitively) aadc_valuation_core, ql
)

# NG PORT. The MOCK backend is bound alongside the ORE one only on request.
# 3rdparty/aadc-valuation-worker/mock/AADCMockPricing.hpp has NOT been ported to
# aadc-ng: it calls the 1.x named-mark overloads (markAsInput(std::string&) /
# markAsOutput(name)), which aadc-ng does not have — NG attaches a name
# separately via markAsPrint — and reaches for `aadc::value`, which has no NG
# counterpart. With the mock in, the whole module fails to compile, taking the
# ORE bindings (the ones python/test_ore_worker.py exercises) down with it.
# Off by default; flip on once the mock is ported.
option(BUILD_ORE_PYTHON_MOCK "Also bind the (unported) mock worker" OFF)
if(BUILD_ORE_PYTHON_MOCK)
    target_link_libraries(aadc_ore_pricing PRIVATE aadc_valuation_mock)
    target_compile_definitions(aadc_ore_pricing PRIVATE AADC_ORE_PYTHON_WITH_MOCK)
endif()

target_compile_options(aadc_ore_pricing PRIVATE ${AADC_AVX2_FLAG})
