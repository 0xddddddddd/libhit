add_executable(small_bitmap main.cc)
target_link_libraries(small_bitmap PRIVATE libhit)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_link_options(small_bitmap PRIVATE /LARGEADDRESSAWARE)
endif()
set_property(TARGET small_bitmap PROPERTY FOLDER "example")
add_test(NAME small_bitmap COMMAND small_bitmap)

install(TARGETS small_bitmap RUNTIME DESTINATION .)
