add_executable(small_bitmap_async_build main.cc)
target_link_libraries(small_bitmap_async_build PRIVATE libhit)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(small_bitmap_async_build PRIVATE /LARGEADDRESSAWARE)
endif()
set_property(TARGET small_bitmap_async_build PROPERTY FOLDER "example")
add_test(NAME small_bitmap_async_build COMMAND small_bitmap_async_build)

install(TARGETS small_bitmap_async_build RUNTIME DESTINATION .)
