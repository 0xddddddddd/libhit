find_package(Python3 COMPONENTS Development.Module REQUIRED)

Python3_add_library(libhit_python MODULE WITH_SOABI libhit_module.cc)
target_link_libraries(libhit_python PRIVATE libhit)
set_target_properties(libhit_python PROPERTIES
    OUTPUT_NAME "libhit"
    FOLDER "python"
)

install(TARGETS libhit_python LIBRARY DESTINATION .)
