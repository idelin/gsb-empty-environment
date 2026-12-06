cmake_minimum_required(VERSION 3.16)
project(w07_4b8c72a4c6 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On CLT-only macOS images where xcode-select has no active developer directory,
# the /usr/bin/ar and /usr/bin/ranlib shims fail through xcrun. Prefer the real
# toolchain binaries shipped next to clang when present; standard Xcode installs
# keep using the default archiver.
if(APPLE)
    set(_link16_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_link16_clt_bin}/ar"
       AND (NOT CMAKE_AR OR CMAKE_AR MATCHES "(^|/)ar$"))
        set(CMAKE_AR "${_link16_clt_bin}/ar" CACHE FILEPATH "Static archiver" FORCE)
    endif()
    if(EXISTS "${_link16_clt_bin}/ranlib"
       AND (NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "(^|/)ranlib$"))
        set(CMAKE_RANLIB "${_link16_clt_bin}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

option(LINK16_BUILD_TESTS "Build Link 16 security engine unit tests" ON)
option(LINK16_BUILD_DEMO "Build Link 16 security engine demo" ON)

enable_testing()

add_library(link16_security STATIC
    src/types.cpp
    src/crypto.cpp
    src/replay_window.cpp
    src/cvll.cpp
    src/j_frame.cpp
    src/engine.cpp
    src/scheduler.cpp
)

target_include_directories(link16_security PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(link16_security PRIVATE /W4 /permissive-)
else()
    target_compile_options(link16_security PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

if(LINK16_BUILD_TESTS)
    add_executable(link16_tests tests/test_link16.cpp)
    target_link_libraries(link16_tests PRIVATE link16_security)
    if(MSVC)
        target_compile_options(link16_tests PRIVATE /W4)
    else()
        target_compile_options(link16_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        )
    endif()
    add_test(NAME link16_unit_tests COMMAND link16_tests)
endif()

if(LINK16_BUILD_DEMO)
    add_executable(link16_demo examples/demo.cpp)
    target_link_libraries(link16_demo PRIVATE link16_security)
    if(MSVC)
        target_compile_options(link16_demo PRIVATE /W4)
    else()
        target_compile_options(link16_demo PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
        )
    endif()
    add_test(NAME link16_demo_smoke COMMAND link16_demo)
endif()
