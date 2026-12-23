if(NOT WIN32)
    message(FATAL_ERROR "e_libhit_fne is supported on Windows only.")
endif()

set(E_LIBHIT_ELIB_DIR "${CMAKE_SOURCE_DIR}/third-party/e/elib")

add_library(e_libhit_fne SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/e_libhit_fne.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/e_libhit_fne.def"
    "${E_LIBHIT_ELIB_DIR}/fnshare.cpp"
)

target_include_directories(e_libhit_fne PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${E_LIBHIT_ELIB_DIR}"
)

target_link_libraries(e_libhit_fne PRIVATE
    libhit
    e_libhit_static
)

target_compile_features(e_libhit_fne PRIVATE cxx_std_20)

if(MSVC)
    set_property(TARGET e_libhit_fne PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/e_libhit_fne.cc" PROPERTIES
        COMPILE_OPTIONS "/source-charset:utf-8;/execution-charset:gbk"
    )
    target_link_options(e_libhit_fne PRIVATE
        $<$<CONFIG:Release>:/INCREMENTAL:NO>
    )
endif()

set_target_properties(e_libhit_fne PROPERTIES
    OUTPUT_NAME "e_libhit"
    PREFIX ""
    SUFFIX ".fne"
)
