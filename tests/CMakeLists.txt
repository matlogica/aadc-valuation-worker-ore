# AADC Valuation Worker ORE - Tests

include(GoogleTest)

if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
endif()

add_executable(aadc-valuation-ore-test-suite
    test_ore_valuation.cpp
)

target_link_libraries(aadc-valuation-ore-test-suite PRIVATE
    aadc_valuation_ore
    gtest_main
)

target_compile_options(aadc-valuation-ore-test-suite PRIVATE ${AADC_AVX2_FLAG})

gtest_discover_tests(aadc-valuation-ore-test-suite)
