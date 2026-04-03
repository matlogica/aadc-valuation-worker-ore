# AADC Valuation Worker ORE - Tests

if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
endif()

find_package(Boost REQUIRED COMPONENTS unit_test_framework filesystem)

# Boost.Test based ORE test suite
add_executable(aadc-valuation-ore-test-suite
    testsuite_ore.cpp
    oreconfig.cpp
    aadcpricingworker.cpp
    aadcpricingworker_berms.cpp
    discountbondprobe_test.cpp
    lgmrollback_extfunc_test.cpp
    mocklgmbuilder_test.cpp
    orelgmbuilder_test.cpp
    sensitivity_framework_test.cpp
    xva_aadc_test.cpp
    ql_lm_aadc_test.cpp
    ql_lm_propagation_test.cpp
    volprobe_test.cpp
    lgm_single_alpha_test.cpp
    lm_reverse_propagation_test.cpp
    aadcbermudantest.cpp
)

target_link_libraries(aadc-valuation-ore-test-suite PRIVATE
    aadc_valuation_ore
    Boost::unit_test_framework
    Boost::filesystem
)

target_compile_options(aadc-valuation-ore-test-suite PRIVATE ${AADC_AVX2_FLAG})

target_include_directories(aadc-valuation-ore-test-suite PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
