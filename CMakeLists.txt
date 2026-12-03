cmake_minimum_required(VERSION 3.16)

# In minimal macOS Command Line Tools environments the /usr/bin/ar and
# /usr/bin/ranlib xcode-select shims can fail with "No developer tools were
# found" when no active developer directory is configured. Prefer the real
# archiver tools shipped with the Command Line Tools when they exist. This
# runs before project() so tool detection records the working archiver.
if(APPLE AND NOT CMAKE_AR AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static library archiver" FORCE)
endif()
if(APPLE AND NOT CMAKE_RANLIB AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static library indexer" FORCE)
endif()

project(w04_ba5a939299 CXX C)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# rme_gpt: ARM RME Granule Protection Table verification library.

option(RME_GPT_BUILD_CLI "Build rme_gpt_check command line tool" ON)
option(RME_GPT_BUILD_EXAMPLES "Build firmware monitor integration example" ON)
option(RME_GPT_BUILD_TESTS "Build unit and C ABI tests" ON)

set(RME_GPT_LIB_SOURCES
    src/rme_gpt.cpp
    src/rme_gpt_c.cpp
)

add_library(rme_gpt STATIC ${RME_GPT_LIB_SOURCES})
add_library(rme_gpt::rme_gpt ALIAS rme_gpt)
target_include_directories(rme_gpt PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(rme_gpt PUBLIC cxx_std_17)
set_target_properties(rme_gpt PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(MSVC)
    target_compile_options(rme_gpt PRIVATE /W4 /permissive-)
else()
    target_compile_options(rme_gpt PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

if(RME_GPT_BUILD_CLI)
    add_executable(rme_gpt_check tools/rme_gpt_check.cpp)
    target_link_libraries(rme_gpt_check PRIVATE rme_gpt::rme_gpt)
    if(NOT MSVC)
        target_compile_options(rme_gpt_check PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(RME_GPT_BUILD_EXAMPLES)
    add_executable(firmware_monitor_example examples/firmware_monitor.cpp)
    target_link_libraries(firmware_monitor_example PRIVATE rme_gpt::rme_gpt)
    if(NOT MSVC)
        target_compile_options(firmware_monitor_example PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(RME_GPT_BUILD_TESTS)
    enable_testing()

    add_executable(rme_gpt_tests tests/rme_gpt_tests.cpp)
    target_link_libraries(rme_gpt_tests PRIVATE rme_gpt::rme_gpt)
    if(NOT MSVC)
        target_compile_options(rme_gpt_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_tests COMMAND rme_gpt_tests)

    # Pure-C consumer of the C ABI. Compiled as C but linked with the C++
    # driver so the static C++ runtime is pulled in.
    add_executable(rme_gpt_c_smoke tests/c_api_smoke.c)
    target_link_libraries(rme_gpt_c_smoke PRIVATE rme_gpt::rme_gpt)
    set_target_properties(rme_gpt_c_smoke PROPERTIES LINKER_LANGUAGE CXX)
    if(NOT MSVC)
        target_compile_options(rme_gpt_c_smoke PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME c_api_smoke COMMAND rme_gpt_c_smoke)

    find_program(SH_EXECUTABLE sh)
    if(RME_GPT_BUILD_CLI AND SH_EXECUTABLE)
        add_test(
            NAME cli_fixtures
            COMMAND ${SH_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cli_tests.sh
                    $<TARGET_FILE:rme_gpt_check>
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures
        )
    endif()

    if(RME_GPT_BUILD_EXAMPLES)
        add_test(NAME monitor_example COMMAND firmware_monitor_example)
    endif()
endif()

install(TARGETS rme_gpt
        ARCHIVE DESTINATION lib
        LIBRARY DESTINATION lib
        RUNTIME DESTINATION bin)
install(DIRECTORY include/rme_gpt DESTINATION include)
