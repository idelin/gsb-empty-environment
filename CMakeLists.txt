cmake_minimum_required(VERSION 3.16)

# The managed macOS command-line-tools environment may expose /usr/bin/ar as
# an xcrun shim. Prefer the real archive tool when it is available.
if (APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    if (NOT DEFINED CMAKE_AR OR CMAKE_AR STREQUAL "" OR CMAKE_AR STREQUAL "/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "" FORCE)
    endif()
    if (NOT DEFINED CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "" OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "" FORCE)
    endif()
endif()

project(cmp_authentication CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cmp_auth
    src/der.cpp
    src/crypto.cpp
    src/identity.cpp
    src/parser.cpp
    src/session.cpp
)
target_include_directories(cmp_auth
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
if (MSVC)
    target_compile_options(cmp_auth PRIVATE /W4)
else()
    target_compile_options(cmp_auth PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if (BUILD_TESTING)
    add_executable(cmp_auth_tests tests/test_cmp.cpp)
    target_link_libraries(cmp_auth_tests PRIVATE cmp_auth)
    target_include_directories(cmp_auth_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME cmp_auth_tests COMMAND cmp_auth_tests)
endif()
