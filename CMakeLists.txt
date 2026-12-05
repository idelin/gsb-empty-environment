cmake_minimum_required(VERSION 3.16)
project(w06_7f328f7c74 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# In restricted macOS sandboxes /usr/bin/ar can be the xcode-select shim
# that fails when no active developer directory is configured.  Prefer the
# real Command Line Tools archiver when the default resolution hits that
# stub.  Normal Xcode/CLT setups are unaffected because the hint path is
# only used when the binary actually exists there.
if(APPLE)
    find_program(SZG_REAL_AR NAMES ar
        HINTS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(SZG_REAL_AR AND (NOT CMAKE_AR OR CMAKE_AR MATCHES "/usr/bin/ar$"))
        set(CMAKE_AR "${SZG_REAL_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    find_program(SZG_REAL_RANLIB NAMES ranlib
        HINTS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(SZG_REAL_RANLIB AND (NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "/usr/bin/ranlib$"))
        set(CMAKE_RANLIB "${SZG_REAL_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

option(SZG_BUILD_TESTS "Build the sevenzip_guard unit tests" ON)
option(SZG_BUILD_CLI "Build the 7zguard command line tool" ON)

add_library(szguard STATIC
    src/scanner.cpp
    src/file_scan.cpp
)
target_include_directories(szguard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(szguard PRIVATE
    -Wall -Wextra -Wpedantic
)

if(SZG_BUILD_CLI)
    add_executable(7zguard tools/7zguard_cli.cpp)
    target_link_libraries(7zguard PRIVATE szguard)
    target_compile_options(7zguard PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(SZG_BUILD_TESTS)
    enable_testing()
    add_executable(szguard_tests
        tests/test_main.cpp
        tests/test_number.cpp
        tests/test_signature.cpp
        tests/test_graph.cpp
        tests/test_nesting_bomb.cpp
        tests/test_robustness.cpp
    )
    target_include_directories(szguard_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(szguard_tests PRIVATE szguard)
    target_compile_options(szguard_tests PRIVATE
        -Wall -Wextra -Wpedantic
        -Wno-missing-field-initializers
    )
    add_test(NAME szguard_unit_tests COMMAND szguard_tests)
endif()
