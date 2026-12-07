cmake_minimum_required(VERSION 3.16)
project(w08_421a1ef238 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(SSCP_SOURCES
    src/crypto/sha256.cpp
    src/crypto/hmac_sha256.cpp
    src/crypto/hkdf.cpp
    src/crypto/aes.cpp
    src/crypto/gcm.cpp
    src/frame.cpp
    src/reassembly.cpp
    src/session.cpp
    src/session_api.cpp
    src/stream_decoder.cpp
)

# An object library keeps every translation unit reusable without requiring a
# static-archiver (ar), which matters on minimal embedded/CI toolchains.
add_library(sscp OBJECT ${SSCP_SOURCES})
target_include_directories(sscp
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(sscp PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(sscp_tests tests/test_sscp.cpp ${SSCP_SOURCES})
target_include_directories(sscp_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(sscp_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME sscp_tests COMMAND sscp_tests)

# Convenience static archive for host toolchains that ship a working ar.
add_custom_target(sscp_archive
    COMMAND ${CMAKE_AR} rcs libsscp.a
            $<TARGET_OBJECTS:sscp>
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Building libsscp.a static archive")
