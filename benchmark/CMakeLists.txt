cmake_minimum_required(VERSION 3.23)

project(libhit_compare_benchmark LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LIBHIT_BENCHMARK_MARCH_NATIVE "Enable -march=native on non-MSVC compilers" ON)
option(LIBHIT_BENCHMARK_AVX512 "Enable AVX-512 benchmarks" OFF)
option(LIBHIT_BENCHMARK_YARA "Enable libyara core algorithm benchmark" ON)
option(LIBHIT_FETCH_LIBHAT "Fetch BasedInc/libhat v0.11.1 if missing" ON)
option(LIBHIT_FETCH_YARA "Fetch VirusTotal/yara v4.6.0 if missing" ON)

set(LIBHIT_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    CACHE PATH "Path to libhit include directory")
set(LIBHIT_BENCHMARK_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third-party/benchmark"
    CACHE PATH "Path to local Google Benchmark source directory")
set(LIBHAT_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third-party/libhat"
    CACHE PATH "Path to local BasedInc/libhat source directory")
set(LIBYARA_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third-party/yara"
    CACHE PATH "Path to local VirusTotal/yara source directory")

# 1. libhit (header-only)
if(NOT TARGET libhit)
    add_library(libhit INTERFACE)
    target_include_directories(libhit INTERFACE "${LIBHIT_INCLUDE_DIR}")
    if(NOT MSVC AND LIBHIT_BENCHMARK_MARCH_NATIVE)
        target_compile_options(libhit INTERFACE -march=native)
    endif()
endif()

# 2. Google Benchmark (submodule: third-party/benchmark)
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

# 3. BasedInc/libhat (submodule: third-party/libhat)
if(NOT TARGET libhat::libhat)
    set(LIBHAT_TESTING OFF CACHE BOOL "" FORCE)
    set(LIBHAT_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LIBHAT_INSTALL_TARGET OFF CACHE BOOL "" FORCE)
    set(LIBHAT_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)

    if(NOT EXISTS "${LIBHAT_SOURCE_DIR}/CMakeLists.txt")
        if(NOT LIBHIT_FETCH_LIBHAT)
            message(FATAL_ERROR
                "libhat is missing at '${LIBHAT_SOURCE_DIR}'. "
                "Initialize submodule third-party/libhat, enable LIBHIT_FETCH_LIBHAT, "
                "or set LIBHAT_SOURCE_DIR.")
        endif()
        include(FetchContent)
        FetchContent_Declare(libhat
            GIT_REPOSITORY https://github.com/BasedInc/libhat.git
            GIT_TAG v0.11.1
            GIT_SHALLOW TRUE
            SOURCE_DIR "${LIBHAT_SOURCE_DIR}"
        )
        FetchContent_MakeAvailable(libhat)
    else()
        add_subdirectory("${LIBHAT_SOURCE_DIR}"
            "${CMAKE_CURRENT_BINARY_DIR}/third-party/libhat"
            EXCLUDE_FROM_ALL)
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

# 4. VirusTotal/yara core algorithm only (submodule: third-party/yara; no business layer)
if(LIBHIT_BENCHMARK_YARA)
    if(NOT EXISTS "${LIBYARA_SOURCE_DIR}/libyara/ahocorasick.c")
        if(NOT LIBHIT_FETCH_YARA)
            message(FATAL_ERROR
                "yara is missing at '${LIBYARA_SOURCE_DIR}'. "
                "Initialize submodule third-party/yara, enable LIBHIT_FETCH_YARA, "
                "or set LIBYARA_SOURCE_DIR.")
        endif()
        include(FetchContent)
        FetchContent_Declare(yara
            GIT_REPOSITORY https://github.com/VirusTotal/yara.git
            GIT_TAG v4.6.0
            GIT_SHALLOW TRUE
            SOURCE_DIR "${LIBYARA_SOURCE_DIR}"
        )
        FetchContent_MakeAvailable(yara)
    endif()

    set(LIBYARA_DIR "${LIBYARA_SOURCE_DIR}/libyara")
    add_library(yara_core STATIC
        "${LIBYARA_DIR}/ahocorasick.c"
        "${LIBYARA_DIR}/arena.c"
        "${LIBYARA_DIR}/atoms.c"
        "${LIBYARA_DIR}/bitmask.c"
        "${LIBYARA_DIR}/mem.c"
        "${LIBYARA_DIR}/stack.c"
        "${LIBYARA_DIR}/stream.c"
    )
    target_include_directories(yara_core PUBLIC
        "${LIBYARA_DIR}/include"
        "${LIBYARA_DIR}"
        "${LIBYARA_SOURCE_DIR}"
    )
    target_compile_definitions(yara_core PRIVATE
        _CRT_SECURE_NO_WARNINGS
        YR_BUILDING_STATIC_LIB
        BUCKETS_128
        CHECKSUM_1B
    )
    if(MSVC)
        target_compile_options(yara_core PRIVATE /wd4005 /wd4273 /wd4090 /wd4244 /wd4267 /wd4996)
    endif()
    set_property(TARGET yara_core PROPERTY FOLDER "third-party")

    target_link_libraries(libhit_compare_benchmark PRIVATE yara_core)
    target_compile_definitions(libhit_compare_benchmark PRIVATE LIBHIT_BENCHMARK_ENABLE_YARA=1)
endif()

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
