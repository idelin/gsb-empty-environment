cmake_minimum_required(VERSION 3.16)
project(w02_2ce7558aee CXX)

# Some macOS sandboxes ship /usr/bin/ar as an xcode-select shim that fails when
# no active developer directory is configured. Prefer the real CommandLineTools
# archiver when it is present so the static library builds out of the box.
if(APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The library is required to build with exactly the mandated strict warning set.
add_compile_options(-std=c++17 -Wall -Wextra -Wconversion -Werror)

add_library(luks2guard STATIC
    src/sha256.cpp
    src/json.cpp
    src/luks2.cpp
)
target_include_directories(luks2guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(luks2_tests
    tests/luks2_tests.cpp
)
target_link_libraries(luks2_tests PRIVATE luks2guard)
target_compile_definitions(luks2_tests PRIVATE
    LUKS2_FIXTURE_DIR="${CMAKE_BINARY_DIR}/luks2_fixtures"
)
set_target_properties(luks2_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

add_executable(luks2_verify
    tools/luks2_verify.cpp
)
target_link_libraries(luks2_verify PRIVATE luks2guard)
set_target_properties(luks2_verify PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

enable_testing()

add_test(NAME unit_tests COMMAND luks2_tests)

set(FIXTURE_DIR ${CMAKE_BINARY_DIR}/luks2_fixtures)

add_test(NAME cli_compliant
    COMMAND $<TARGET_FILE:luks2_verify> ${FIXTURE_DIR}/compliant.luks2
)
set_tests_properties(cli_compliant PROPERTIES DEPENDS unit_tests)

add_test(NAME cli_checksum_tamper
    COMMAND $<TARGET_FILE:luks2_verify> ${FIXTURE_DIR}/tampered-checksum.luks2
)
set_tests_properties(cli_checksum_tamper PROPERTIES
    DEPENDS unit_tests
    WILL_FAIL TRUE
)

add_test(NAME cli_overlap
    COMMAND $<TARGET_FILE:luks2_verify> ${FIXTURE_DIR}/overlap-keyslot-segment.luks2
)
set_tests_properties(cli_overlap PROPERTIES
    DEPENDS unit_tests
    WILL_FAIL TRUE
)

add_test(NAME cli_seqid_conflict
    COMMAND $<TARGET_FILE:luks2_verify> ${FIXTURE_DIR}/seqid-conflict.luks2
)
set_tests_properties(cli_seqid_conflict PROPERTIES
    DEPENDS unit_tests
    WILL_FAIL TRUE
)

add_test(NAME cli_weak_pbkdf2
    COMMAND $<TARGET_FILE:luks2_verify> ${FIXTURE_DIR}/weak-pbkdf2-sha1.luks2
)
set_tests_properties(cli_weak_pbkdf2 PROPERTIES
    DEPENDS unit_tests
    WILL_FAIL TRUE
)

add_test(NAME cli_ecb_downgrade
    COMMAND $<TARGET_FILE:luks2_verify> ${FIXTURE_DIR}/ecb-downgrade.luks2
)
set_tests_properties(cli_ecb_downgrade PROPERTIES
    DEPENDS unit_tests
    WILL_FAIL TRUE
)
