cmake_minimum_required(VERSION 3.16)

# Some minimal macOS command-line environments expose /usr/bin/ar as an
# xcode-select shim without an active developer directory.  Prefer the real
# Command Line Tools archive tools when they are present.
if(APPLE AND NOT CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver used for static libraries" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Index generator used for static libraries" FORCE)
    endif()
endif()

project(w08_23e302f53f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(RFID_AUTH_BUILD_TESTS "Build RFID authentication engine unit tests" ON)

add_library(rfid_auth STATIC
    src/aes128.cpp
    src/wire_codec.cpp
    src/crypto_suite.cpp
    src/auth_engine.cpp
)

target_include_directories(rfid_auth PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(rfid_auth PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(RFID_AUTH_BUILD_TESTS)
    enable_testing()

    add_executable(rfid_auth_tests tests/test_auth_engine.cpp)
    target_link_libraries(rfid_auth_tests PRIVATE rfid_auth)
    target_include_directories(rfid_auth_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(rfid_auth_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME rfid_auth_unit_tests COMMAND rfid_auth_tests)
endif()

include(GNUInstallDirs)
install(TARGETS rfid_auth
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/rfid
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
