if(NOT WIN32)
    message(FATAL_ERROR "e_libhit targets are supported on Windows only.")
endif()

set(E_LIBHIT_ELIB_DIR "${CMAKE_SOURCE_DIR}/third-party/e/elib")

add_library(e_libhit_static STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/e_libhit_static.cc"
    "${E_LIBHIT_ELIB_DIR}/fnshare.cpp"
)

target_include_directories(e_libhit_static PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${E_LIBHIT_ELIB_DIR}"
)

target_link_libraries(e_libhit_static PRIVATE libhit)

target_compile_definitions(e_libhit_static PRIVATE
    _CONSOLE
    $<$<STREQUAL:${CMAKE_SIZEOF_VOID_P},4>:WIN32>
)

target_compile_features(e_libhit_static PRIVATE cxx_std_20)

if(MSVC)
    set_property(TARGET e_libhit_static PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_compile_options(e_libhit_static PRIVATE
        /W3
        /sdl
        /permissive-
        /MP
        $<$<CONFIG:Release>:/Gy /Oi>
    )
endif()

set_target_properties(e_libhit_static PROPERTIES
    OUTPUT_NAME "e_libhit_static"
    PREFIX ""
    SUFFIX ".lib"
)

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

target_compile_definitions(e_libhit_fne PRIVATE
    _CONSOLE
    $<$<STREQUAL:${CMAKE_SIZEOF_VOID_P},4>:WIN32>
)

target_compile_features(e_libhit_fne PRIVATE cxx_std_20)

if(MSVC)
    set_property(TARGET e_libhit_fne PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_compile_options(e_libhit_fne PRIVATE
        /W3
        /sdl
        /permissive-
        /MP
        $<$<CONFIG:Release>:/Gy /Oi>
    )
endif()

set_target_properties(e_libhit_fne PROPERTIES
    OUTPUT_NAME "e_libhit"
    PREFIX ""
    SUFFIX ".fne"
)
