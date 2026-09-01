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
    add_compile_definitions(_USE_MATH_DEFINES BOOST_ALL_NO_LIB NOMINMAX)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|i.86)$")
    set(AADC_AVX2_FLAG -mavx2)
else()
    # X86-ONLY. Set for every non-MSVC compiler, this stopped the build dead at
    # the first QuantLib source file on Apple Silicon: clang rejects the flag
    # outright ("unsupported option '-mavx2' for target 'arm64-apple-darwin'").
    # aadc-ng is architecture-aware by itself; only this flag was not.
    set(AADC_AVX2_FLAG "")
endif()

# NG PORT. Boost 1.84+ ships a `constexpr` ldexp path
# (boost/math/ccmath/ldexp.hpp) that QuantLib pulls in transitively via
# boost.math. idoubleNG is a non-literal type and cannot be used in constexpr
# evaluation, so the build fails there. Disabling ccmath forces boost.math back
# onto the runtime <cmath> path. Harmless on older boost (the define is unused).
add_compile_definitions(BOOST_MATH_NO_CCMATH)

# NG PORT. 1.x-shaped includes that survive across QL/ORE and this repo
# (<aadc/idouble.h>, <aadc/aadc.h>, <aadc/computeblocks/KernelRunner.hpp>,
# <aadcext/ql/levenbergmarquardt.hpp>, <aadcext/ql/solver1d.hpp>) resolve to
# forwarders/shims in aadcng-compat/ rather than to an AADC 1.x SDK. Kept as a
# separate directory so no ORE source needed editing just for the header swap.
set(AADC_NG_COMPAT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/aadcng-compat)

# ─── Core (brings in AADC, aadc_valuation_core targets) ─────────────────────
set(BUILD_VALUATION_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_VALUATION_PYTHON OFF CACHE BOOL "" FORCE)
add_subdirectory(3rdparty/aadc-valuation-worker)

# ─── ORE (QuantLib + QuantExt + OREData + OREAnalytics) ─────────────────────
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/ORE/CMakeLists.txt")
    # Build the stock ORE `ore` CLI too. It links the SAME AADC-patched ORE/QL
    # libraries but never enters startRecording(), so idouble behaves as a plain
    # double throughout and its numbers must match upstream ORE exactly. That
    # makes it the reference this port is validated against:
    #   * NPVs from `ore` vs `ore-aadc` isolates tape RECORDING/REPLAY defects
    #     from ordinary pricing differences;
    #   * `ore`'s sensitivity analytic is BUMP-AND-REVALUE, so its deltas are a
    #     finite-difference reference for ore-aadc's adjoint deltas.
    # (No AADC 1.x SDK is available to A/B against — it is a commercial download
    # — so agreement with non-recording ORE is the strongest check obtainable.)
    set(ORE_BUILD_APP ON CACHE BOOL "" FORCE)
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
    # NG PORT: 1.x's AADC_ALLOW_TO_PASSIVE_BOOL is spelled
    # AADCNG_ALLOW_TO_PASSIVE_BOOL by aadc-ng.
    target_compile_definitions(ql_library PUBLIC AADC_QL AADCNG_ALLOW_TO_PASSIVE_BOOL QL_USE_STD_SHARED_PTR)
    # NG PORT: force-include ql/types.hpp into every TU that links ql_library so
    # the boost/std interop rows for idoubleNG (fpclassify, signbit, promote
    # traits, hash) are visible BEFORE any boost/math header arrives through a
    # transitive QL include. Without this the ordering is per-TU luck.
    target_compile_options(ql_library PUBLIC
        ${AADC_AVX2_FLAG}
        -include ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/ORE/QuantLib/ql/types.hpp)
    target_link_libraries(ql_library PUBLIC aadc)
    # NG PORT: <aadc/...> and <aadcext/...> resolve into the compat shim tree.
    target_include_directories(ql_library SYSTEM PUBLIC ${AADC_NG_COMPAT_DIR})
    # AADC extensions (LevenbergMarquardt etc.) need Eigen
    # Use vendored Eigen 3.4.0 (header-only, no build needed)
    set(EIGEN_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/eigen)
    if(NOT EXISTS "${EIGEN_INCLUDE_DIR}/Eigen/Dense")
        message(FATAL_ERROR "Eigen not found at ${EIGEN_INCLUDE_DIR}. Run: git submodule update --init 3rdparty/eigen")
    endif()
    target_include_directories(ql_library SYSTEM PUBLIC ${EIGEN_INCLUDE_DIR})
    message(STATUS "Eigen: ${EIGEN_INCLUDE_DIR} (vendored 3.4.0)")

    set(ORE_FOUND TRUE)
    message(STATUS "ORE: building from 3rdparty/ORE (QL + QLE + OREData + OREAnalytics)")
else()
    set(ORE_FOUND FALSE)
    message(STATUS "ORE: NOT FOUND (3rdparty/ORE not populated)")
endif()

# ─── ORE valuation library ──────────────────────────────────────────────────
add_library(aadc_valuation_ore SHARED
    src/OREConfig.cpp
    src/OREKernelRecorder.cpp
    src/OREPortfolioParser.cpp
    src/AADCPricingWorker.cpp
    src/OREParConverter.cpp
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

# ─── Precompiled header (experimental) ──────────────────────────────────────
# Use -DUSE_PCH=ON with absolute AADC_ROOT to enable.
option(USE_PCH "Use precompiled headers for faster builds" OFF)

# ─── ore-aadc application ───────────────────────────────────────────────────
find_package(Boost REQUIRED COMPONENTS filesystem)
add_executable(ore-aadc src/ore_aadc_app.cpp)
target_link_libraries(ore-aadc PRIVATE
    aadc_valuation_ore
    Boost::filesystem
)
if(MSVC)
    target_link_options(ore-aadc PRIVATE /MANIFEST:NO)
endif()
target_compile_options(ore-aadc PRIVATE ${AADC_AVX2_FLAG})
target_include_directories(ore-aadc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# ─── SDK feature detection: host-native scalar JIT selector (aadc-ng #659) ────
# hostScalarJitBackend() arrived with aadc-ng#659; older SDKs do not have it.
# Detect rather than pin a version, so the tree builds against either. When
# absent, compileKernel() falls back to CAADNG_Backend_CScalarF64 -- always
# present, always correct, merely slower to install. NEVER to a hardcoded JIT
# id: those are arch-paired and the wrong one installs zero segments silently.
get_target_property(_aadc_inc aadc INTERFACE_INCLUDE_DIRECTORIES)
# UNSET THE CACHE FIRST. find_file writes a cached FILEPATH and skips the search
# entirely when it is already set, so re-running cmake in an existing build dir
# against a DIFFERENT SDK keeps the old header and the old answer. Both
# directions are bad: a stale TRUE against an SDK without the symbol is a hard
# compile error at hostScalarJitBackend(); a stale FALSE against one that has it
# silently selects the C backend -- measured at 110 s against 0.10 s for 200
# kernels -- with no diagnostic beyond a STATUS line nobody reads on a rebuild.
unset(_aadc_api_hdr CACHE)
find_file(_aadc_api_hdr aadcNG/apiNG.h
          HINTS ${_aadc_inc} ${CMAKE_PREFIX_PATH}
          PATH_SUFFIXES include NO_DEFAULT_PATH)
set(AADCNG_HAS_HOST_JIT FALSE)
if(_aadc_api_hdr)
    file(READ "${_aadc_api_hdr}" _aadc_api_src)
    if(_aadc_api_src MATCHES "CAADNG_Ctl_HostScalarJitBackend")
        set(AADCNG_HAS_HOST_JIT TRUE)
        target_compile_definitions(aadc_valuation_ore PUBLIC AADCNG_HAS_HOST_JIT_BACKEND=1)
    endif()
endif()
message(STATUS "aadc-ng #659 host-native scalar JIT selector: ${AADCNG_HAS_HOST_JIT}")


add_executable(per-trade-kernel-cost tools/per_trade_kernel_cost.cpp)
target_link_libraries(per-trade-kernel-cost PRIVATE aadc_valuation_ore Boost::filesystem)
target_compile_options(per-trade-kernel-cost PRIVATE ${AADC_AVX2_FLAG})
target_include_directories(per-trade-kernel-cost PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

add_executable(liverisk-recording-bench tools/liverisk_recording_bench.cpp)
target_link_libraries(liverisk-recording-bench PRIVATE aadc_valuation_ore Boost::filesystem)
target_compile_options(liverisk-recording-bench PRIVATE ${AADC_AVX2_FLAG})
target_include_directories(liverisk-recording-bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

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
message(STATUS "  Compiler:     ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  C++ Standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "  Build Type:   ${CMAKE_BUILD_TYPE}")
message(STATUS "  Shared Libs:  ${BUILD_SHARED_LIBS}")
message(STATUS "  ORE:          ${ORE_FOUND}")
message(STATUS "  Boost:        ${Boost_VERSION} (${Boost_LIBRARY_DIRS})")
message(STATUS "  Eigen:        ${EIGEN_INCLUDE_DIR}")
message(STATUS "  AADC:         ${AADC_ROOT}")
message(STATUS "  AADC Lib:     ${AADC_LIB}")
message(STATUS "  Build Tests:  ${BUILD_ORE_TESTS}")
message(STATUS "  Build Python: ${BUILD_ORE_PYTHON}")
message(STATUS "")
