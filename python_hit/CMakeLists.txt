find_package(Python3 COMPONENTS Development.SABIModule REQUIRED)

Python3_add_library(libhit_python MODULE WITH_SOABI USE_SABI 3.11 libhit_module.cc)
target_link_libraries(libhit_python PRIVATE libhit)
target_compile_features(libhit_python PRIVATE cxx_std_20)
set_target_properties(libhit_python PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    OUTPUT_NAME "libhit"
    FOLDER "python"
)

install(TARGETS libhit_python LIBRARY DESTINATION .)
install(FILES libhit.pyi DESTINATION .)
