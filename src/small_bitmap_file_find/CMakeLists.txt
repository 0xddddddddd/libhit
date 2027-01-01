add_executable(small_bitmap_file_find main.cc)
target_link_libraries(small_bitmap_file_find PRIVATE libhit)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(small_bitmap_file_find PRIVATE /LARGEADDRESSAWARE)
endif()
set_property(TARGET small_bitmap_file_find PROPERTY FOLDER "example")
add_test(NAME small_bitmap_file_find COMMAND small_bitmap_file_find)

install(TARGETS small_bitmap_file_find RUNTIME DESTINATION .)
