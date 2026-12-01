cmake_minimum_required(VERSION 3.16)
project(w02_56d75bd71d LANGUAGES CXX)

if(APPLE)
    get_filename_component(_cose_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_cose_cxx_bin "${_cose_cxx_real}" DIRECTORY)
    if(EXISTS "${_cose_cxx_bin}/ar")
        set(CMAKE_AR "${_cose_cxx_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_cose_cxx_bin}/ranlib")
        set(CMAKE_RANLIB "${_cose_cxx_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(COSE_WARNING_FLAGS -Wall -Wextra -Wconversion -Werror)

add_library(cose_encrypt0 STATIC
    src/cbor_deterministic.cpp
    src/encrypt0.cpp
)
target_include_directories(cose_encrypt0
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(cose_encrypt0 PRIVATE ${COSE_WARNING_FLAGS})

enable_testing()

add_executable(cose_encrypt0_tests tests/test_encrypt0.cpp)
target_link_libraries(cose_encrypt0_tests PRIVATE cose_encrypt0)
target_compile_options(cose_encrypt0_tests PRIVATE ${COSE_WARNING_FLAGS})

add_test(NAME cose_encrypt0_tests COMMAND cose_encrypt0_tests)
