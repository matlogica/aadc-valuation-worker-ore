cmake_minimum_required(VERSION 3.16)
project(TestAADCLink LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)

if(MSVC)
    add_compile_definitions(_USE_MATH_DEFINES NOMINMAX BOOST_ALL_NO_LIB)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
endif()

# AADC
if(NOT AADC_ROOT)
    set(AADC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/aadc")
endif()
add_library(aadc INTERFACE)
target_include_directories(aadc INTERFACE ${AADC_ROOT}/include)
if(WIN32)
    find_library(AADC_LIB NAMES
        aadc-avx2-mt-vc143-x64-MD aadc-avx2-mt-vc142-x64-MD
        PATHS ${AADC_ROOT}/lib NO_DEFAULT_PATH)
else()
    find_library(AADC_LIB NAMES aadc-avx2 PATHS ${AADC_ROOT}/lib NO_DEFAULT_PATH)
endif()
message(STATUS "AADC_LIB: ${AADC_LIB}")
target_link_libraries(aadc INTERFACE ${AADC_LIB})

# Boost (header-only for this test, but link thread to trigger auto-link test)
find_package(Boost REQUIRED COMPONENTS thread filesystem)

# Test executable
add_executable(test_link test_link.cpp)
target_link_libraries(test_link PRIVATE aadc Boost::thread Boost::filesystem)
target_compile_options(test_link PRIVATE ${AADC_AVX2_FLAG})
target_compile_definitions(test_link PRIVATE AADC_QL AADC_ALLOW_TO_PASSIVE_BOOL)
if(MSVC)
    target_link_options(test_link PRIVATE /MANIFEST:NO)
endif()
