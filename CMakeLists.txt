cmake_minimum_required(VERSION 3.20)

# Select 32-bit Visual Studio builds by default when the caller did not choose
# an architecture. This must happen before project() enables the C++ toolchain.
if(WIN32 AND NOT DEFINED CMAKE_GENERATOR_PLATFORM)
    if("$ENV{PROCESSOR_ARCHITECTURE}" MATCHES "^(ARM64|arm64|aarch64)$"
       OR "$ENV{PROCESSOR_ARCHITEW6432}" MATCHES "^(ARM64|arm64|aarch64)$")
        set(CMAKE_GENERATOR_PLATFORM ARM64 CACHE STRING "Target platform" FORCE)
    else()
        set(CMAKE_GENERATOR_PLATFORM Win32 CACHE STRING "Target platform" FORCE)
    endif()
endif()

# Use the VS 2019 (v142) toolset by default for E-language builds when the caller
# did not pass -T, so e_libhit_static.lib matches E-language's static linker STL.
if(WIN32 AND LIBHIT_BUILD_E AND NOT CMAKE_GENERATOR_TOOLSET)
    set(CMAKE_GENERATOR_TOOLSET "v142" CACHE STRING "Platform toolset" FORCE)
endif()

# Set default install directory to ./bin (non-MSVC only)
if(NOT MSVC AND CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_SOURCE_DIR}/bin" CACHE PATH "Install directory" FORC
E)
    message(STATUS "Install prefix set to: ${CMAKE_INSTALL_PREFIX}")
endif()

project(libhit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Organize generated Visual Studio targets into solution folders.
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

option(LIBHIT_BUILD_PYTHON "Build Python extension module" OFF)
option(LIBHIT_BUILD_E "Build E-language support library (Windows only)" OFF)
option(LIBHIT_BUILD_TESTS "Build examples, tests, and benchmark" ON)
option(LIBHIT_BUILD_BENCHMARK "Build libhit vs libhat vs std::search comparison benchmark" OFF)
option(LIBHIT_MARCH_NATIVE "Enable -march=native on non-MSVC compilers" ON)

# Shared header-only library target used by the independent example projects.
add_library(libhit INTERFACE)
target_include_directories(libhit INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")

# Optional Standalone Asio (used by hex_bitmap_mt.hpp for IOCP / io_uring async file writes).
set(LIBHIT_ASIO_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third-party/asio/include")
if(EXISTS "${LIBHIT_ASIO_INCLUDE_DIR}/asio.hpp")
    target_include_directories(libhit INTERFACE "${LIBHIT_ASIO_INCLUDE_DIR}")
    target_compile_definitions(libhit INTERFACE ASIO_STANDALONE)
    if(UNIX AND NOT APPLE)
        include(CheckIncludeFile)
        find_library(LIBHIT_URING_LIB uring)
        check_include_file(liburing.h LIBHIT_HAVE_LIBURING_H)
        if(LIBHIT_URING_LIB AND LIBHIT_HAVE_LIBURING_H)
            target_compile_definitions(libhit INTERFACE ASIO_HAS_IO_URING)
            target_link_libraries(libhit INTERFACE "${LIBHIT_URING_LIB}")
        endif()
    endif()
endif()

if(NOT MSVC AND LIBHIT_MARCH_NATIVE)
    target_compile_options(libhit INTERFACE -march=native)
endif()

if(LIBHIT_BUILD_TESTS)
    enable_testing()

    # Benchmark v1.10.0 is kept in third-party/benchmark. Fetch it on configure
    # only when the local checkout is absent, while allowing an offline override.
    option(LIBHIT_FETCH_BENCHMARK "Fetch Google Benchmark v1.10.0 if missing" ON)
    set(LIBHIT_BENCHMARK_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third-party/benchmark"
        CACHE PATH "Local Google Benchmark source directory")

    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)

    if(NOT EXISTS "${LIBHIT_BENCHMARK_SOURCE_DIR}/CMakeLists.txt")
        if(NOT LIBHIT_FETCH_BENCHMARK)
            message(FATAL_ERROR
                "Google Benchmark is missing at '${LIBHIT_BENCHMARK_SOURCE_DIR}'. "
                "Enable LIBHIT_FETCH_BENCHMARK or provide the source directory.")
        endif()
        include(FetchContent)
        FetchContent_Declare(google_benchmark
            GIT_REPOSITORY https://github.com/google/benchmark.git
            GIT_TAG v1.10.0
            GIT_SHALLOW TRUE
            SOURCE_DIR "${LIBHIT_BENCHMARK_SOURCE_DIR}"
        )
        FetchContent_MakeAvailable(google_benchmark)
    else()
        add_subdirectory("${LIBHIT_BENCHMARK_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/third-party/benchmark" EXCLUDE_FROM_ALL)
    endif()

    # Keep all Google Benchmark targets, including targets in nested CMake
    # directories, under a dedicated Visual Studio solution folder.
    function(libhit_set_directory_targets_folder directory folder_name)
        get_property(_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(_target IN LISTS _targets)
            set_property(TARGET "${_target}" PROPERTY FOLDER "${folder_name}")
        endforeach()

        get_property(_subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
        foreach(_subdirectory IN LISTS _subdirectories)
            libhit_set_directory_targets_folder("${_subdirectory}" "${folder_name}")
        endforeach()
    endfunction()
    libhit_set_directory_targets_folder("${LIBHIT_BENCHMARK_SOURCE_DIR}" "third-party")

    set(LIBHIT_GOOGLETEST_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third-party/googletest"
        CACHE PATH "Local GoogleTest source directory")

    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)

    if(NOT EXISTS "${LIBHIT_GOOGLETEST_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR
            "GoogleTest is missing at '${LIBHIT_GOOGLETEST_SOURCE_DIR}'. "
            "Initialize the third-party/googletest submodule or provide LIBHIT_GOOGLETEST_SOURCE_DIR.")
    endif()
    add_subdirectory("${LIBHIT_GOOGLETEST_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/third-party/googletest" EXCLUDE_FROM_ALL)
    libhit_set_directory_targets_folder("${LIBHIT_GOOGLETEST_SOURCE_DIR}" "third-party")

    add_subdirectory(src/small)
    add_subdirectory(src/small_file)
    add_subdirectory(src/small_filter)
    add_subdirectory(src/small_bitmap)
    add_subdirectory(src/small_bitmap_async_build)
    add_subdirectory(src/small_bitmap_file_find)
    add_subdirectory(src/small_bitmap_rip_test)
    add_subdirectory(src/small_bitmap_file_rip_test)
    add_subdirectory(src/small_single_byte)
    if(WIN32 AND MSVC)
        add_subdirectory(src/small_process)
    endif()
    add_subdirectory(test/random)
    add_subdirectory(test/random_bitmap)
    add_subdirectory(test/contract)
    add_subdirectory(test)
endif()

if(LIBHIT_BUILD_BENCHMARK)
    add_subdirectory(benchmark)
endif()

if(LIBHIT_BUILD_PYTHON)
    add_subdirectory(python_hit)
endif()

if(LIBHIT_BUILD_E)
    if(WIN32)
        add_subdirectory(e_libhit)
    else()
        message(WARNING "LIBHIT_BUILD_E is only supported on Windows; skipping e_libhit targets.")
    endif()
endif()
