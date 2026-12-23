if(NOT WIN32)
    message(FATAL_ERROR "e_libhit targets are supported on Windows only.")
endif()

add_subdirectory(e_libhit_static)
add_subdirectory(e_libhit_fne)
