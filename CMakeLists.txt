cmake_minimum_required(VERSION 3.16)
project(w06_2b903c565e CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    execute_process(
        COMMAND /usr/bin/ar --version
        RESULT_VARIABLE SDLS_DEFAULT_AR_RESULT
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT SDLS_DEFAULT_AR_RESULT EQUAL 0 AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

add_library(sdls
    src/aes.cpp
    src/gcm.cpp
    src/secure_frame.cpp
)
target_include_directories(sdls PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(sdls PRIVATE -Wall -Wextra -Wpedantic)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(sdls PRIVATE -Wconversion -Wshadow)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(sdls_tests tests/test_sdls.cpp)
    target_link_libraries(sdls_tests PRIVATE sdls)
    target_compile_options(sdls_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME sdls_tests COMMAND sdls_tests)
endif()
