cmake_minimum_required(VERSION 3.16)
project(zrtp_verifier VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    # Some sandboxed/CI hosts cannot query xcode-select even though the
    # standalone toolchain is installed. Point CMake at the real tools.
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Standalone archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Standalone symbol indexer" FORCE)
endif()

add_library(zrtp_verifier
    src/aes_cfb.cpp
    src/auth.cpp
    src/crypto.cpp
    src/handshake.cpp
    src/key_derivation.cpp
    src/messages.cpp
    src/retained_secret.cpp
    src/wire.cpp
)

target_include_directories(zrtp_verifier
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(zrtp_verifier PUBLIC cxx_std_17)
add_library(zrtp::verifier ALIAS zrtp_verifier)

if(MSVC)
    target_compile_options(zrtp_verifier PRIVATE /W4)
else()
    target_compile_options(zrtp_verifier PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(zrtp_verifier_tests tests/test_zrtp.cpp)
    target_link_libraries(zrtp_verifier_tests PRIVATE zrtp_verifier)
    add_test(NAME zrtp_verifier_tests COMMAND zrtp_verifier_tests)
endif()

include(GNUInstallDirs)
install(TARGETS zrtp_verifier
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
