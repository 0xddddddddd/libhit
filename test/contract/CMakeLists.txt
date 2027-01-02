add_executable(libhit_contract_test main.cc)
target_link_libraries(libhit_contract_test PRIVATE libhit GTest::gtest)
set_property(TARGET libhit_contract_test PROPERTY FOLDER "test")
add_test(NAME libhit_contract_test COMMAND libhit_contract_test)
