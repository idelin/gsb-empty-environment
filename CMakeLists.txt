cmake_minimum_required(VERSION 3.16)
project(w05_e7ba012bed VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On macOS hosts whose active developer directory is unset, the /usr/bin/ar
# and /usr/bin/ranlib xcode-select shims fail. Prefer the real Command Line
# Tools archiver when it is present; Linux/other platforms keep the defaults.
if(APPLE)
    set(LDACS_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${LDACS_CLT_BIN}/ar")
        set(CMAKE_AR "${LDACS_CLT_BIN}/ar" CACHE FILEPATH "Static archive tool" FORCE)
    endif()
    if(EXISTS "${LDACS_CLT_BIN}/ranlib")
        set(CMAKE_RANLIB "${LDACS_CLT_BIN}/ranlib" CACHE FILEPATH "Archive index tool" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LDACS_BUILD_TESTS "Build the LDACS unit test suite" ON)
option(LDACS_BUILD_EXAMPLES "Build the LDACS end-to-end demo" ON)

# Core library: C++17 standard library only, self-contained crypto.
add_library(ldacs_auth STATIC
    src/sha256.cpp
    src/hmac_sha256.cpp
    src/aes128.cpp
    src/gcm128.cpp
    src/hkdf.cpp
    src/frame.cpp
    src/nonce.cpp
    src/replay_window.cpp
    src/handover.cpp
    src/session.cpp
    src/authenticator.cpp
)

target_include_directories(ldacs_auth PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(ldacs_auth PRIVATE
    -Wall -Wextra -Wpedantic
)

set_target_properties(ldacs_auth PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)

include(GNUInstallDirs)
install(TARGETS ldacs_auth ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ldacs DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(LDACS_BUILD_TESTS)
    enable_testing()

    add_executable(ldacs_tests
        tests/main.cpp
        tests/test_crypto.cpp
        tests/test_frame.cpp
        tests/test_protocol.cpp
    )
    target_link_libraries(ldacs_tests PRIVATE ldacs_auth)
    target_compile_options(ldacs_tests PRIVATE
        -Wall -Wextra -Wpedantic
    )
    add_test(NAME ldacs_unit_tests COMMAND ldacs_tests)
endif()

if(LDACS_BUILD_EXAMPLES)
    add_executable(ldacs_demo examples/demo.cpp)
    target_link_libraries(ldacs_demo PRIVATE ldacs_auth)
    target_compile_options(ldacs_demo PRIVATE
        -Wall -Wextra -Wpedantic
    )
    if(LDACS_BUILD_TESTS)
        add_test(NAME ldacs_demo_scenario COMMAND ldacs_demo)
    endif()
endif()
