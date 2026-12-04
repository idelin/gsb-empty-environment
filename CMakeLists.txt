cmake_minimum_required(VERSION 3.16)
project(krb_fast_verify LANGUAGES CXX VERSION 1.0.0)

# On some macOS sandboxes the /usr/bin/ar and /usr/bin/ranlib xcode-select
# shims fail because no active developer directory is selected, even though the
# real Command Line Tools binaries are present. Prefer the real archiver when
# the detected one is that shim. This is a no-op on normal toolchains.
if(APPLE)
    if(CMAKE_AR MATCHES "/usr/bin/ar$" AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(CMAKE_RANLIB MATCHES "/usr/bin/ranlib$" AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(KRB_FAST_BUILD_TESTS "Build the krb_fast unit tests" ON)

add_library(krb_fast STATIC
    src/der.cpp
    src/kerberos.cpp
    src/software_crypto.cpp
    src/verifier.cpp
)

target_include_directories(krb_fast PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(krb_fast PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(krb_fast PRIVATE /W4 /permissive-)
else()
    target_compile_options(krb_fast PRIVATE -Wall -Wextra -Wpedantic)
endif()

# The library is intentionally zero-dependency: no OpenSSL / Boost / etc.

include(GNUInstallDirs)
install(TARGETS krb_fast
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/krb_fast
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

if(KRB_FAST_BUILD_TESTS)
    enable_testing()

    add_executable(krb_fast_tests
        tests/main.cpp
        tests/test_der.cpp
        tests/test_crypto_vectors.cpp
        tests/test_asn1.cpp
        tests/test_verifier.cpp
    )

    target_include_directories(krb_fast_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(krb_fast_tests PRIVATE krb_fast)

    if(MSVC)
        target_compile_options(krb_fast_tests PRIVATE /W4)
    else()
        target_compile_options(krb_fast_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME krb_fast_unit_tests COMMAND krb_fast_tests)
endif()

option(KRB_FAST_BUILD_EXAMPLES "Build the host integration example" ON)
if(KRB_FAST_BUILD_EXAMPLES)
    add_executable(krb_fast_example examples/host_integration.cpp)
    target_link_libraries(krb_fast_example PRIVATE krb_fast)
    if(MSVC)
        target_compile_options(krb_fast_example PRIVATE /W4)
    else()
        target_compile_options(krb_fast_example PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()
