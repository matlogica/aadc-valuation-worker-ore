# AADC Valuation Worker - ORE Backend
cmake_minimum_required(VERSION 3.16)
project(AADCValuationWorkerORE VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# AVX2 flag: platform-aware
if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
endif()

# ─── Core (brings in AADC, aadc_valuation_core targets) ─────────────────────
set(BUILD_VALUATION_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_VALUATION_PYTHON OFF CACHE BOOL "" FORCE)
add_subdirectory(3rdparty/aadc-valuation-worker)

# ─── QuantLib ────────────────────────────────────────────────────────────────
# Build QuantLib from 3rdparty/ORE (which contains QuantLib source)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/ORE/CMakeLists.txt")
    # Disable QuantLib extras we don't need
    set(QL_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
    set(QL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(QL_BUILD_TEST_SUITE OFF CACHE BOOL "" FORCE)
    set(QL_INSTALL_BENCHMARK OFF CACHE BOOL "" FORCE)
    set(QL_INSTALL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(QL_INSTALL_TEST_SUITE OFF CACHE BOOL "" FORCE)
    set(QL_INSTALL_LIBRARY OFF CACHE BOOL "" FORCE)
    set(QL_INSTALL_HEADERS OFF CACHE BOOL "" FORCE)
    set(QL_INSTALL_CMAKE OFF CACHE BOOL "" FORCE)
    # Override install() and export() to no-op while building QuantLib as subdirectory
    # (QuantLib's install/export targets reference our aadc IMPORTED target which breaks)
    macro(install)
    endmacro()
    macro(export)
    endmacro()
    add_subdirectory(3rdparty/ORE EXCLUDE_FROM_ALL)
    # Restore real commands
    macro(install)
        _install(${ARGV})
    endmacro()
    macro(export)
        _export(${ARGV})
    endmacro()
    # QuantLib's AADC-patched types.hpp needs AADC headers
    target_link_libraries(ql_library PUBLIC aadc)
    set(QUANTLIB_FOUND TRUE)
    message(STATUS "QuantLib: building from 3rdparty/ORE")
else()
    set(QUANTLIB_FOUND FALSE)
    message(STATUS "QuantLib: NOT FOUND (3rdparty/ORE not present)")
endif()

# ─── Include path mapping ───────────────────────────────────────────────────
# ORE source files use these include patterns:
#   <orea/aadc/X.hpp>              → src/X.hpp
#   <orea/aadc/core/Y.hpp>         → core headers from aadc_valuation_core
#   <ql/...>                        → QuantLib headers
#   <ored/...> and <orea/...>      → ORE headers (not yet available)
#
# We create symlink-like include structure via include directories:
#   src/ is mapped so that <orea/aadc/X.hpp> resolves
#   core/ is mapped so that <orea/aadc/core/Y.hpp> resolves

# ─── Include path mapping for <orea/aadc/...> style includes ────────────────
# ORE source files use #include <orea/aadc/X.hpp> and <orea/aadc/core/Y.hpp>
# Create symlink structure in build dir to resolve these:
#   build/include/orea/aadc/       -> src/ files
#   build/include/orea/aadc/core/  -> valuation-worker core/ headers
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/include/orea)

# Symlink: include/orea/aadc -> src/ (so <orea/aadc/OREConfig.hpp> finds src/OREConfig.hpp)
file(CREATE_LINK
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/include/orea/aadc
    SYMBOLIC)

# Symlink: src/core -> valuation-worker core/ (so <orea/aadc/core/AADCPricingWorkerT.hpp> works)
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/core")
    file(CREATE_LINK
        ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/aadc-valuation-worker/core
        ${CMAKE_CURRENT_SOURCE_DIR}/src/core
        SYMBOLIC)
endif()

# ─── ORE valuation library ──────────────────────────────────────────────────
add_library(aadc_valuation_ore STATIC
    src/OREConfig.cpp
    src/OREKernelRecorder.cpp
    src/OREPortfolioParser.cpp
    src/AADCPricingWorker.cpp
)

target_include_directories(aadc_valuation_ore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/include    # for <orea/aadc/...> resolution
)

target_link_libraries(aadc_valuation_ore PUBLIC aadc_valuation_core)
target_compile_options(aadc_valuation_ore PRIVATE ${AADC_AVX2_FLAG})

if(QUANTLIB_FOUND)
    target_link_libraries(aadc_valuation_ore PUBLIC ql_library)
endif()

# ─── Tests ───────────────────────────────────────────────────────────────────
option(BUILD_ORE_TESTS "Build ORE test executables" OFF)
if(BUILD_ORE_TESTS)
    if(NOT TARGET gtest)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        add_subdirectory(3rdparty/aadc-valuation-worker/3rdparty/googletest)
    endif()
    add_subdirectory(tests)
endif()

# ─── Python bindings ────────────────────────────────────────────────────────
option(BUILD_ORE_PYTHON "Build ORE Python bindings" OFF)
if(BUILD_ORE_PYTHON)
    if(NOT TARGET pybind11::module)
        add_subdirectory(3rdparty/aadc-valuation-worker/3rdparty/pybind11)
    endif()
    add_subdirectory(python)
endif()

# ─── Summary ────────────────────────────────────────────────────────────────
message(STATUS "")
message(STATUS "AADC Valuation Worker ORE Configuration:")
message(STATUS "  Version:      ${PROJECT_VERSION}")
message(STATUS "  C++ Standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "  QuantLib:     ${QUANTLIB_FOUND}")
message(STATUS "  Build Tests:  ${BUILD_ORE_TESTS}")
message(STATUS "  Build Python: ${BUILD_ORE_PYTHON}")
message(STATUS "")
