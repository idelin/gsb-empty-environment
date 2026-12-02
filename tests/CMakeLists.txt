function(mcbin_add_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE mcbin)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

mcbin_add_test(test_framing)
mcbin_add_test(test_store)
mcbin_add_test(test_session)
mcbin_add_test(test_concurrency)

find_package(Threads REQUIRED)
target_link_libraries(test_concurrency PRIVATE Threads::Threads)
