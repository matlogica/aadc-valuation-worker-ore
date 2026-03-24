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

# ─── ORE / QuantLib include paths ───────────────────────────────────────────
# ORE repo layout (no CMake - header/source trees):
#   3rdparty/ORE/QuantLib/ql/        → <ql/...>
#   3rdparty/ORE/QuantExt/qle/       → <qle/...>
#   3rdparty/ORE/OREData/ored/       → <ored/...>
#   3rdparty/ORE/OREAnalytics/orea/  → <orea/...>
set(ORE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/ORE)

if(EXISTS "${ORE_ROOT}/QuantLib/ql")
    set(ORE_FOUND TRUE)
    message(STATUS "ORE: found at ${ORE_ROOT}")

    # Boost (required by QuantLib)
    find_package(Boost REQUIRED)

    # ORE include interface library
    add_library(ore_includes INTERFACE)
    target_include_directories(ore_includes INTERFACE
        ${ORE_ROOT}/QuantLib        # for <ql/...>
        ${ORE_ROOT}/QuantExt        # for <qle/...>
        ${ORE_ROOT}/OREData         # for <ored/...>
        ${ORE_ROOT}/OREAnalytics    # for <orea/...>
    )
    target_link_libraries(ore_includes INTERFACE Boost::boost aadc)
else()
    set(ORE_FOUND FALSE)
    message(STATUS "ORE: NOT FOUND (3rdparty/ORE not populated)")
endif()

# ─── Include path mapping for <orea/aadc/...> style includes ────────────────
# ORE source files use #include <orea/aadc/X.hpp> and <orea/aadc/core/Y.hpp>
# Our src/ files ARE the orea/aadc/ files. Create symlinks:
#   OREAnalytics/orea/aadc -> src/     (so <orea/aadc/OREConfig.hpp> resolves)
#   src/core -> valuation-worker core/ (so <orea/aadc/core/AADCPricingWorkerT.hpp> works)
if(NOT EXISTS "${ORE_ROOT}/OREAnalytics/orea/aadc")
    file(CREATE_LINK
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${ORE_ROOT}/OREAnalytics/orea/aadc
        SYMBOLIC)
endif()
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
)

target_link_libraries(aadc_valuation_ore PUBLIC aadc_valuation_core)
target_compile_options(aadc_valuation_ore PRIVATE ${AADC_AVX2_FLAG})

if(ORE_FOUND)
    target_link_libraries(aadc_valuation_ore PUBLIC ore_includes)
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
message(STATUS "  ORE:          ${ORE_FOUND}")
message(STATUS "  Build Tests:  ${BUILD_ORE_TESTS}")
message(STATUS "  Build Python: ${BUILD_ORE_PYTHON}")
message(STATUS "")
