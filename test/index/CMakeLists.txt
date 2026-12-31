add_executable(libhit_index_test main.cc)
target_link_libraries(libhit_index_test PRIVATE libhit)
set_property(TARGET libhit_index_test PROPERTY FOLDER "test")
add_test(NAME libhit_index_test COMMAND libhit_index_test)
