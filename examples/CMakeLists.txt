add_executable(spdmv_demo spdmv_demo.cpp)
target_link_libraries(spdmv_demo PRIVATE spdmv)
# The demo reuses the deterministic scripted peer from the test support header.
target_include_directories(spdmv_demo PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
)

if(MSVC)
    target_compile_options(spdmv_demo PRIVATE /W4)
else()
    target_compile_options(spdmv_demo PRIVATE -Wall -Wextra -Wpedantic)
endif()
