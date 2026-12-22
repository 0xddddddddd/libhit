add_executable(small_process main.cc)
target_link_libraries(small_process PRIVATE libhit)
set_property(TARGET small_process PROPERTY FOLDER "example")
add_test(NAME small_process COMMAND small_process)

install(TARGETS small_process RUNTIME DESTINATION .)