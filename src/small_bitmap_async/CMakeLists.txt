add_executable(small_bitmap_async main.cc)
target_link_libraries(small_bitmap_async PRIVATE libhit)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(small_bitmap_async PRIVATE /LARGEADDRESSAWARE)
endif()
set_property(TARGET small_bitmap_async PROPERTY FOLDER "example")

install(TARGETS small_bitmap_async RUNTIME DESTINATION .)
