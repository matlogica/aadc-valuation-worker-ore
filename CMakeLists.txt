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

# ─── Core (brings in AADC, gtest, pybind11 targets) ─────────────────────────
set(BUILD_VALUATION_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_VALUATION_PYTHON OFF CACHE BOOL "" FORCE)
add_subdirectory(3rdparty/aadc-valuation-worker)

# ─── ORE (configure as needed for your ORE build) ───────────────────────────
# Uncomment and configure for your ORE installation:
# set(ORE_ROOT "" CACHE PATH "Path to ORE installation")
# find_package(ORE REQUIRED)
# -- OR --
# add_subdirectory(3rdparty/ORE)

# ─── ORE valuation library ──────────────────────────────────────────────────
# Note: Change to STATIC and add .cpp sources once ORE dependencies are configured:
#   add_library(aadc_valuation_ore STATIC
#       src/OREConfig.cpp
#       src/OREKernelRecorder.cpp
#       src/OREPortfolioParser.cpp
#       src/AADCPricingWorker.cpp
#   )
# For now, INTERFACE allows the project to configure without ORE:
add_library(aadc_valuation_ore INTERFACE)
target_include_directories(aadc_valuation_ore INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(aadc_valuation_ore INTERFACE aadc_valuation_core)
# target_link_libraries(aadc_valuation_ore INTERFACE/PUBLIC <ore_targets>)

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
message(STATUS "  Build Tests:  ${BUILD_ORE_TESTS}")
message(STATUS "  Build Python: ${BUILD_ORE_PYTHON}")
message(STATUS "")
