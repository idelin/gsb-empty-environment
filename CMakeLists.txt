cmake_minimum_required(VERSION 3.16)
project(dlms_hls_gmac_auth LANGUAGES CXX)

# Some macOS command-line-only environments expose a broken /usr/bin/ar
# xcrun shim. Prefer the real Command Line Tools archiver when present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_CXX_ARCHIVE_CREATE
        "/Library/Developer/CommandLineTools/usr/bin/ar qc <TARGET> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_APPEND
        "/Library/Developer/CommandLineTools/usr/bin/ar rc <TARGET> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_FINISH
        "/Library/Developer/CommandLineTools/usr/bin/ranlib <TARGET>")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(dlms_auth STATIC
    src/ber.cpp
    src/association.cpp
    src/security.cpp
    src/ic_store.cpp
    src/session.cpp
)

target_include_directories(dlms_auth PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(dlms_auth PUBLIC cxx_std_17)

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(dlms_auth PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(DLMS_AUTH_BUILD_TESTS "Build the zero-dependency unit tests" ON)
if (DLMS_AUTH_BUILD_TESTS)
    enable_testing()
    add_executable(dlms_auth_tests tests/test_dlms_auth.cpp)
    target_link_libraries(dlms_auth_tests PRIVATE dlms_auth)
    if (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(dlms_auth_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME dlms_auth_tests COMMAND dlms_auth_tests)
endif()

include(GNUInstallDirs)
install(TARGETS dlms_auth
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(FILES include/dlms/auth.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/dlms
)
install(DIRECTORY include/dlms/auth
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/dlms
)
