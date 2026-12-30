cmake_minimum_required(VERSION 3.23)

project(libhit_compare_benchmark LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LIBHIT_BENCHMARK_MARCH_NATIVE "Enable -march=native on non-MSVC compilers" ON)
option(LIBHIT_BENCHMARK_AVX512 "Enable AVX-512 benchmarks" OFF)
option(LIBHIT_FETCH_LIBHAT "Fetch BasedInc/libhat if local checkout is missing" ON)

set(LIBHIT_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    CACHE PATH "Path to libhit include directory")
set(LIBHIT_BENCHMARK_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third-party/benchmark"
    CACHE PATH "Path to local Google Benchmark source directory")
set(LIBHAT_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third-party/libhat"
    CACHE PATH "Optional local BasedInc/libhat source directory")

# 1. libhit (header-only)
if(NOT TARGET libhit)
    add_library(libhit INTERFACE)
    target_include_directories(libhit INTERFACE "${LIBHIT_INCLUDE_DIR}")
    if(NOT MSVC AND LIBHIT_BENCHMARK_MARCH_NATIVE)
        target_compile_options(libhit INTERFACE -march=native)
    endif()
endif()

# 2. Google Benchmark (from D:\code\libhit\third-party\benchmark)
if(NOT TARGET benchmark::benchmark)
    if(NOT EXISTS "${LIBHIT_BENCHMARK_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR
            "Google Benchmark not found at '${LIBHIT_BENCHMARK_SOURCE_DIR}'. "
            "Please initialize third-party/benchmark or set LIBHIT_BENCHMARK_SOURCE_DIR.")
    endif()

    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)

    add_subdirectory("${LIBHIT_BENCHMARK_SOURCE_DIR}"
        "${CMAKE_CURRENT_BINARY_DIR}/third-party/benchmark"
        EXCLUDE_FROM_ALL)
endif()

# 3. BasedInc/libhat
if(NOT TARGET libhat::libhat)
    set(LIBHAT_TESTING OFF CACHE BOOL "" FORCE)
    set(LIBHAT_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LIBHAT_INSTALL_TARGET OFF CACHE BOOL "" FORCE)
    set(LIBHAT_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)

    if(EXISTS "${LIBHAT_SOURCE_DIR}/CMakeLists.txt")
        add_subdirectory("${LIBHAT_SOURCE_DIR}"
            "${CMAKE_CURRENT_BINARY_DIR}/third-party/libhat"
            EXCLUDE_FROM_ALL)
    else()
        if(NOT LIBHIT_FETCH_LIBHAT)
            message(FATAL_ERROR
                "libhat not found at '${LIBHAT_SOURCE_DIR}'. "
                "Enable LIBHIT_FETCH_LIBHAT or set LIBHAT_SOURCE_DIR.")
        endif()
        include(FetchContent)
        FetchContent_Declare(libhat
            GIT_REPOSITORY https://github.com/BasedInc/libhat.git
            GIT_TAG v0.11.1
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(libhat)
    endif()

    if(TARGET libhat)
        set_property(TARGET libhat PROPERTY FOLDER "third-party")
    endif()
endif()

add_executable(libhit_compare_benchmark main.cc)
target_link_libraries(libhit_compare_benchmark PRIVATE
    libhit
    libhat::libhat
    benchmark::benchmark
)

if(WIN32)
    target_link_libraries(libhit_compare_benchmark PRIVATE shlwapi)
    if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
        # Allow 32-bit Win32 builds to allocate 1024 MiB buffers cleanly on 64-bit Windows
        target_link_options(libhit_compare_benchmark PRIVATE /LARGEADDRESSAWARE)
    endif()
endif()

if(LIBHIT_BENCHMARK_AVX512)
    target_compile_definitions(libhit_compare_benchmark PRIVATE LIBHIT_BENCHMARK_ENABLE_AVX512=1)
endif()

if(NOT MSVC AND LIBHIT_BENCHMARK_MARCH_NATIVE)
    target_compile_options(libhit_compare_benchmark PRIVATE -march=native)
endif()

set_property(TARGET libhit_compare_benchmark PROPERTY FOLDER "benchmark")
