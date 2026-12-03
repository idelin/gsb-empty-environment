cmake_minimum_required(VERSION 3.16)

# Headless macOS sessions can have /usr/bin/ar as an xcode-select shim that
# fails when no developer directory is active. Prefer the real Command Line
# Tools archiver when it is present; the fallback keeps normal platforms.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
endif()

project(w04_d646431724 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(lua_chunk_guard STATIC
    src/lua54_inspect.cpp
)
target_include_directories(lua_chunk_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(lua_chunk_guard PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

# Command-line inspector.
add_executable(lua54-inspect tools/lua54_inspect_cli.cpp)
target_link_libraries(lua54-inspect PRIVATE lua_chunk_guard)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(lua54-inspect PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Minimal integration example.
add_executable(lua54-example examples/basic_usage.cpp)
target_link_libraries(lua54-example PRIVATE lua_chunk_guard)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(lua54-example PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Corpus generator (writes tests/corpus/*.luac + manifest.tsv).
add_executable(lua54-corpus-gen tools/lua54_corpus_gen.cpp)
target_include_directories(lua54-corpus-gen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tools)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(lua54-corpus-gen PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(LUA54_BUILD_TESTS "Build the lua_chunk_guard test suite" ON)
if(LUA54_BUILD_TESTS)
    enable_testing()

    add_executable(lua54-tests tests/test_lua54.cpp)
    target_include_directories(lua54-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tools
    )
    target_compile_definitions(lua54-tests PRIVATE
        LUA54_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus"
    )
    target_link_libraries(lua54-tests PRIVATE lua_chunk_guard)
    add_dependencies(lua54-tests lua54-corpus-gen)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(lua54-tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    # Regenerate the shipped corpus before running the test binary so the
    # on-disk manifest always matches the scenario definitions.
    add_custom_command(TARGET lua54-tests PRE_BUILD
        COMMAND $<TARGET_FILE:lua54-corpus-gen>
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus
        VERBATIM
    )

    add_test(NAME lua54_test_suite COMMAND lua54-tests)

    add_test(NAME lua54_cli_valid
        COMMAND $<TARGET_FILE:lua54-inspect>
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus/valid_minimal.luac)
    add_test(NAME lua54_cli_reject
        COMMAND $<TARGET_FILE:lua54-inspect>
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus/tamper_bad_signature.luac)
    set_tests_properties(lua54_cli_reject PROPERTIES WILL_FAIL TRUE)

    add_test(NAME lua54_corpus_generator_smoke
        COMMAND $<TARGET_FILE:lua54-corpus-gen>
                $<TARGET_FILE_DIR:lua54-corpus-gen>/corpus-smoke)
endif()
