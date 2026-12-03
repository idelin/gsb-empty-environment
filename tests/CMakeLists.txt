function(add_tss_test test_name source_file)
    add_executable(${test_name} ${source_file})
    target_link_libraries(${test_name} PRIVATE tss)
    target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(${test_name} PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -Wpedantic
        -Wshadow
    )
    add_test(NAME ${test_name} COMMAND ${test_name})
endfunction()

add_tss_test(tss_crosscheck test_crosscheck.cpp)
add_tss_test(tss_shadow test_shadow.cpp)
add_tss_test(tss_minimality test_minimality.cpp)
add_tss_test(tss_versioning test_versioning.cpp)
