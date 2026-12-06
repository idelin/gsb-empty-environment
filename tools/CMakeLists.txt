add_executable(cbfs-audit cbfs_audit_cli.cpp)
target_link_libraries(cbfs-audit PRIVATE cbfs_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cbfs-audit PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_executable(cbfs-make-samples cbfs_sample_gen.cpp)
target_link_libraries(cbfs-make-samples PRIVATE cbfs_audit)
target_include_directories(cbfs-make-samples PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
    ${CMAKE_SOURCE_DIR}/src
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cbfs-make-samples PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()
