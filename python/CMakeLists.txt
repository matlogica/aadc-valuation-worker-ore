# Python bindings for AADC Valuation Worker - ORE backend

if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
endif()

pybind11_add_module(aadc_valuation_worker_ore pyaadc_ore.cpp)

target_link_libraries(aadc_valuation_worker_ore PRIVATE
    aadc_valuation_ore
)

target_compile_options(aadc_valuation_worker_ore PRIVATE ${AADC_AVX2_FLAG})
