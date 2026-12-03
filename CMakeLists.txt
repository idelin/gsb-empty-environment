cmake_minimum_required(VERSION 3.16)

if(CMAKE_HOST_APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(eap_aka_prime_gateway CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(eap_aka_prime
    src/common.cpp
    src/frame.cpp
    src/kdf.cpp
    src/sqn.cpp
    src/kdf_policy.cpp
    src/gateway.cpp
    src/challenge_guard.cpp
)
add_library(eap_aka_prime::eap_aka_prime ALIAS eap_aka_prime)

target_include_directories(eap_aka_prime PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(eap_aka_prime PRIVATE /W4 /WX)
else()
    target_compile_options(eap_aka_prime PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()
add_executable(eap_aka_prime_tests
    tests/test_main.cpp
    tests/test_codec.cpp
    tests/test_kdf.cpp
    tests/test_sqn.cpp
    tests/test_gateway_flow.cpp
)
target_include_directories(eap_aka_prime_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(eap_aka_prime_tests PRIVATE eap_aka_prime)
if(MSVC)
    target_compile_options(eap_aka_prime_tests PRIVATE /W4 /WX)
else()
    target_compile_options(eap_aka_prime_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME eap_aka_prime_tests COMMAND eap_aka_prime_tests)

install(TARGETS eap_aka_prime
    EXPORT eap_aka_primeTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/eap_aka_prime DESTINATION include)
