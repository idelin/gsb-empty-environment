cmake_minimum_required(VERSION 3.16)

# Toolchain robustness for the evaluation image: the standalone Command Line
# Tools are installed under /Library/Developer/CommandLineTools, but
# xcode-select has no active developer directory, so the /usr/bin/{c++,ar,
# ranlib} xcode shims can fail. Seed CMake with the real CLT compiler and
# binutils when they exist and the caller has not chosen a toolchain.
if(APPLE)
    set(_exfat_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(NOT CMAKE_CXX_COMPILER AND EXISTS "${_exfat_clt_bin}/clang++")
        set(CMAKE_CXX_COMPILER "${_exfat_clt_bin}/clang++" CACHE FILEPATH "C++ compiler" FORCE)
    endif()
    if(NOT CMAKE_AR AND EXISTS "${_exfat_clt_bin}/ar")
        set(CMAKE_AR "${_exfat_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(NOT CMAKE_RANLIB AND EXISTS "${_exfat_clt_bin}/ranlib")
        set(CMAKE_RANLIB "${_exfat_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w06_c8e424ce0e CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(exfat_guard STATIC
    src/exfat_guard.cpp
)
target_include_directories(exfat_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(exfat_guard PRIVATE
    -Wall -Wextra -Wpedantic
)

add_executable(exfat_scan tools/exfat_scan.cpp)
target_link_libraries(exfat_scan PRIVATE exfat_guard)
target_compile_options(exfat_scan PRIVATE -Wall -Wextra -Wpedantic)

add_executable(gen_exfat_samples tools/gen_samples.cpp)
target_include_directories(gen_exfat_samples PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(gen_exfat_samples PRIVATE exfat_guard)
target_compile_options(gen_exfat_samples PRIVATE -Wall -Wextra -Wpedantic)

add_executable(exfat_fuzz_smoke tools/fuzz_scan.cpp)
target_include_directories(exfat_fuzz_smoke PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(exfat_fuzz_smoke PRIVATE exfat_guard)
target_compile_options(exfat_fuzz_smoke PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(test_exfat_guard tests/test_exfat_guard.cpp)
target_link_libraries(test_exfat_guard PRIVATE exfat_guard)
target_compile_options(test_exfat_guard PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME exfat_guard_unit_tests COMMAND test_exfat_guard)
add_test(NAME exfat_guard_fuzz_smoke COMMAND exfat_fuzz_smoke)
