add_executable(small_bitmap_thread main.cc)
target_link_libraries(small_bitmap_thread PRIVATE libhit)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(small_bitmap_thread PRIVATE /LARGEADDRESSAWARE)
endif()
set_property(TARGET small_bitmap_thread PROPERTY FOLDER "example")
add_test(NAME small_bitmap_thread COMMAND small_bitmap_thread)

install(TARGETS small_bitmap_thread RUNTIME DESTINATION .)
