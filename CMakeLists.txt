cmake_minimum_required(VERSION 3.16)
project(hdcp23_engine VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_program(HDCP23_AR
    NAMES ar
    HINTS /Library/Developer/CommandLineTools/usr/bin
    PATHS /usr/bin /bin /usr/local/bin /opt/homebrew/bin
    NO_DEFAULT_PATH)
find_program(HDCP23_RANLIB
    NAMES ranlib
    HINTS /Library/Developer/CommandLineTools/usr/bin
    PATHS /usr/bin /bin /usr/local/bin /opt/homebrew/bin
    NO_DEFAULT_PATH)

if(NOT HDCP23_AR)
    message(FATAL_ERROR "Unable to find the ar archiver")
endif()

set(CMAKE_AR "${HDCP23_AR}")
if(HDCP23_RANLIB)
    set(CMAKE_RANLIB "${HDCP23_RANLIB}")
    set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> <TARGET>")
endif()
set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>")

add_library(hdcp23 STATIC
    src/hdcp23/sha256.cpp
    src/hdcp23/hmac.cpp
    src/hdcp23/aes128.cpp
    src/hdcp23/messages.cpp
    src/hdcp23/kdf.cpp
    src/hdcp23/srm.cpp
    src/hdcp23/handshake.cpp
)

target_include_directories(hdcp23 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_options(hdcp23 PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

add_executable(hdcp23_tests
    tests/test_main.cpp
    tests/test_crypto.cpp
    tests/test_codec.cpp
    tests/test_kdf.cpp
    tests/test_srm.cpp
    tests/test_handshake.cpp
)

target_link_libraries(hdcp23_tests PRIVATE hdcp23)
target_compile_options(hdcp23_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

enable_testing()
add_test(NAME hdcp23_unit_tests COMMAND hdcp23_tests)
