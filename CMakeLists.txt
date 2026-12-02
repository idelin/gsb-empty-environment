cmake_minimum_required(VERSION 3.16)
project(udf_security_inspector LANGUAGES CXX)

if(APPLE)
    execute_process(
        COMMAND xcode-select -p
        OUTPUT_VARIABLE UDF_XCODE_DEVELOPER_DIR
        ERROR_QUIET
        RESULT_VARIABLE UDF_XCODE_SELECT_RESULT
    )
    if(NOT UDF_XCODE_SELECT_RESULT EQUAL 0 AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static library archiver" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static library indexer" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(UDF_INSPECTOR_BUILD_TESTS "Build the zero-dependency UDF unit tests" ON)
option(UDF_INSPECTOR_BUILD_CLI "Build the UDF inspection command-line tool" ON)

add_library(udf_inspector STATIC
    src/udf_inspector.cpp
)

target_include_directories(udf_inspector PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "MSVC")
    target_compile_options(udf_inspector PRIVATE /W4 /permissive-)
else()
    target_compile_options(udf_inspector PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(UDF_INSPECTOR_BUILD_CLI)
    add_executable(udf_inspect tools/udf_inspect_cli.cpp)
    target_link_libraries(udf_inspect PRIVATE udf_inspector)
    if(NOT MSVC)
        target_compile_options(udf_inspect PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(UDF_INSPECTOR_BUILD_TESTS)
    enable_testing()

    add_executable(udf_tests
        tests/udf_inspector_test.cpp
    )

    target_link_libraries(udf_tests PRIVATE udf_inspector)

    if(NOT MSVC)
        target_compile_options(udf_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME udf_unit_tests COMMAND udf_tests)
endif()

include(GNUInstallDirs)
install(TARGETS udf_inspector
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/udf_inspector
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
