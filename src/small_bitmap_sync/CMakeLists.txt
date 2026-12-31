add_executable(small_bitmap_sync main.cc)
target_link_libraries(small_bitmap_sync PRIVATE libhit)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(small_bitmap_sync PRIVATE /LARGEADDRESSAWARE)
endif()
set_property(TARGET small_bitmap_sync PROPERTY FOLDER "example")
add_test(NAME small_bitmap_sync COMMAND small_bitmap_sync)

install(TARGETS small_bitmap_sync RUNTIME DESTINATION .)
