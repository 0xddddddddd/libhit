add_executable(small_bitmap_file_rip_test main.cc)
target_link_libraries(small_bitmap_file_rip_test PRIVATE libhit)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(small_bitmap_file_rip_test PRIVATE /LARGEADDRESSAWARE)
endif()
set_property(TARGET small_bitmap_file_rip_test PROPERTY FOLDER "example")
add_test(NAME small_bitmap_file_rip_test COMMAND small_bitmap_file_rip_test)

install(TARGETS small_bitmap_file_rip_test RUNTIME DESTINATION .)
