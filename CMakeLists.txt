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

# ─── ORE (QuantLib + QuantExt + OREData + OREAnalytics) ─────────────────────
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/ORE/CMakeLists.txt")
    # Disable ORE extras we don't need
    set(ORE_BUILD_APP OFF CACHE BOOL "" FORCE)
    set(ORE_BUILD_SWIG OFF CACHE BOOL "" FORCE)
    set(ORE_BUILD_DOC OFF CACHE BOOL "" FORCE)
    set(ORE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(ORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(QL_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
    set(QL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(QL_BUILD_TEST_SUITE OFF CACHE BOOL "" FORCE)

    # Suppress ORE/QL install/export targets (they conflict with our aadc IMPORTED target)
    macro(install)
    endmacro()
    macro(export)
    endmacro()
    add_subdirectory(3rdparty/ORE EXCLUDE_FROM_ALL)
    macro(install)
        _install(${ARGV})
    endmacro()
    macro(export)
        _export(${ARGV})
    endmacro()

    # Enable AADC patches in QuantLib (idouble as Real, ibool, curveId, etc.)
    target_compile_definitions(ql_library PUBLIC AADC_QL AADC_ALLOW_TO_PASSIVE_BOOL QL_USE_STD_SHARED_PTR)
    target_compile_options(ql_library PUBLIC ${AADC_AVX2_FLAG})
    target_link_libraries(ql_library PUBLIC aadc)
    # AADC extensions (LevenbergMarquardt etc.) need Eigen
    find_path(EIGEN_INCLUDE_DIR NAMES Eigen/Dense PATHS
        ${AADC_ROOT}/../3rdparty
        /usr/include/eigen3
        /usr/local/include/eigen3
    )
    if(EIGEN_INCLUDE_DIR)
        target_include_directories(ql_library SYSTEM PUBLIC ${EIGEN_INCLUDE_DIR})
        message(STATUS "Eigen: ${EIGEN_INCLUDE_DIR}")
    endif()

    set(ORE_FOUND TRUE)
    message(STATUS "ORE: building from 3rdparty/ORE (QL + QLE + OREData + OREAnalytics)")
else()
    set(ORE_FOUND FALSE)
    message(STATUS "ORE: NOT FOUND (3rdparty/ORE not populated)")
endif()

# ─── Include path mapping for <orea/aadc/...> style includes ────────────────
# ORE source files use #include <orea/aadc/X.hpp> and <orea/aadc/core/Y.hpp>
# ORE repo already has orea/aadc/ with AADCT0Kernel.hpp and core/.
# We symlink our src/*.hpp files into that directory so they resolve alongside.
set(ORE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/ORE)
set(OREA_AADC_DIR ${ORE_ROOT}/OREAnalytics/orea/aadc)
if(ORE_FOUND AND EXISTS "${OREA_AADC_DIR}")
    file(GLOB SRC_HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp")
    foreach(HDR ${SRC_HEADERS})
        get_filename_component(HDR_NAME ${HDR} NAME)
        if(NOT EXISTS "${OREA_AADC_DIR}/${HDR_NAME}")
            file(CREATE_LINK ${HDR} ${OREA_AADC_DIR}/${HDR_NAME} SYMBOLIC)
        endif()
    endforeach()
endif()

# Symlink core/ into orea/aadc/ so <orea/aadc/core/AADCPricingWorkerT.hpp> resolves
# (ORE repo may ship its own core/ — replace with ours from valuation-worker)
set(CORE_LINK_TARGET ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/aadc-valuation-worker/core)
if(ORE_FOUND AND EXISTS "${OREA_AADC_DIR}")
    if(IS_SYMLINK "${OREA_AADC_DIR}/core")
        # Already a symlink, ensure it points to the right place
    elseif(IS_DIRECTORY "${OREA_AADC_DIR}/core")
        file(RENAME "${OREA_AADC_DIR}/core" "${OREA_AADC_DIR}/core.ore-backup")
        file(CREATE_LINK ${CORE_LINK_TARGET} ${OREA_AADC_DIR}/core SYMBOLIC)
    else()
        file(CREATE_LINK ${CORE_LINK_TARGET} ${OREA_AADC_DIR}/core SYMBOLIC)
    endif()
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
    target_link_libraries(aadc_valuation_ore PUBLIC
        OREAnalytics
        OREData
        QuantExt
        ql_library
    )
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
