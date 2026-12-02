add_executable(buffer_pool_demo buffer_pool_demo.cpp)
target_link_libraries(buffer_pool_demo PRIVATE clockpro)
target_compile_options(buffer_pool_demo PRIVATE -Wall -Wextra -Wpedantic)
