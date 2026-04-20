# Python bindings for AADC Valuation Worker - ORE backend

if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
endif()

pybind11_add_module(aadc_ore_pricing pyaadc_ore_worker.cpp)

target_link_libraries(aadc_ore_pricing PRIVATE
    aadc_valuation_ore
    aadc_valuation_mock
)

target_compile_options(aadc_ore_pricing PRIVATE ${AADC_AVX2_FLAG})
