add_executable(basic_audit basic_audit.cpp)
target_link_libraries(basic_audit PRIVATE gsb_rpc_audit)
if(NOT MSVC)
    target_compile_options(basic_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME basic_audit_smoke
         COMMAND basic_audit
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
