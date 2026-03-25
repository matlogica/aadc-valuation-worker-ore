# AADC Valuation Worker ORE - Tests

if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
endif()

find_package(Boost REQUIRED COMPONENTS unit_test_framework filesystem)

# Boost.Test based ORE test suite
# Each test file is a separate BOOST_AUTO_TEST_SUITE, linked via testsuite_ore.cpp runner
add_executable(aadc-valuation-ore-test-suite
    testsuite_ore.cpp
    oreconfig.cpp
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
