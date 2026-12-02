cmake_minimum_required(VERSION 3.16)
# Some macOS command-line tool installs leave /usr/bin/ar as an xcode-select
# shim even when the real CLT archive tools are available. Prefer the CLT
# tools unless the caller explicitly supplied CMAKE_AR/CMAKE_RANLIB.
if(APPLE AND NOT DEFINED CMAKE_AR AND EXISTS
   /Library/Developer/CommandLineTools/usr/bin/ar)
    set(CMAKE_AR /Library/Developer/CommandLineTools/usr/bin/ar CACHE FILEPATH
        "Archive tool" FORCE)
    set(CMAKE_RANLIB /Library/Developer/CommandLineTools/usr/bin/ranlib CACHE
        FILEPATH "Ranlib tool" FORCE)
endif()

project(gsb_fanotify_arbitrator CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSB_BUILD_TESTS "Build fanotify arbitrator unit tests" ON)
option(GSB_ENABLE_SANITIZERS "Build tests with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_library(fanotify_arbitrator STATIC
    src/fanotify_arbitrator.cpp
)

target_include_directories(fanotify_arbitrator PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(fanotify_arbitrator PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

if(GSB_ENABLE_SANITIZERS)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(fanotify_arbitrator PUBLIC
            -fsanitize=address,undefined -fno-omit-frame-pointer
        )
        target_link_options(fanotify_arbitrator PUBLIC
            -fsanitize=address,undefined
        )
    endif()
endif()

if(GSB_BUILD_TESTS)
    enable_testing()

    add_executable(fanotify_arbitrator_tests
        tests/test_fanotify_arbitrator.cpp
    )

    target_link_libraries(fanotify_arbitrator_tests PRIVATE
        fanotify_arbitrator
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(fanotify_arbitrator_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        )
    endif()

    if(GSB_ENABLE_SANITIZERS)
        target_compile_options(fanotify_arbitrator_tests PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer
        )
        target_link_options(fanotify_arbitrator_tests PRIVATE
            -fsanitize=address,undefined
        )
    endif()

    add_test(
        NAME fanotify_arbitrator_unit_tests
        COMMAND fanotify_arbitrator_tests
    )
endif()
