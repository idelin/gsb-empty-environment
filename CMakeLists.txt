cmake_minimum_required(VERSION 3.20)

project(step21
    VERSION 1.0.0
    DESCRIPTION "Zero-dependency streaming ISO 10303-21 (STEP Part 21) parser"
    LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# On headless macOS runners xcrun can be unavailable even though the CLT
# archiver exists. Prefer the real tool when the usual shim cannot run.
if(APPLE
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar"
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "" FORCE)
endif()

add_library(step21 src/parser.cpp)
add_library(step21::step21 ALIAS step21)

target_compile_features(step21 PUBLIC cxx_std_20)
set_target_properties(step21 PROPERTIES
    CXX_EXTENSIONS OFF
    EXPORT_NAME step21)

target_include_directories(step21
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

if(MSVC)
    target_compile_options(step21 PRIVATE /W4 /permissive-)
else()
    target_compile_options(step21 PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

option(STEP21_BUILD_TESTS "Build the step21 tests" ${PROJECT_IS_TOP_LEVEL})
option(STEP21_BUILD_TOOLS "Build the step21 command-line tools" ${PROJECT_IS_TOP_LEVEL})
option(STEP21_BUILD_FUZZER "Build the libFuzzer harness when supported" OFF)
option(STEP21_BUILD_BENCHMARK "Build the throughput benchmark" OFF)
option(STEP21_ENABLE_ASAN "Build with AddressSanitizer" OFF)
option(STEP21_ENABLE_UBSAN "Build with UndefinedBehaviorSanitizer" OFF)

if(STEP21_ENABLE_ASAN)
    target_compile_options(step21 PUBLIC -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(step21 PUBLIC -fsanitize=address)
endif()
if(STEP21_ENABLE_UBSAN)
    target_compile_options(step21 PUBLIC -fsanitize=undefined -fno-omit-frame-pointer)
    target_link_options(step21 PUBLIC -fsanitize=undefined)
endif()

install(TARGETS step21
    EXPORT step21Targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT step21Targets
    FILE step21Targets.cmake
    NAMESPACE step21::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/step21)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/step21ConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/step21Config.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/step21Config.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/step21)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/step21Config.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/step21ConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/step21)

if(STEP21_BUILD_TESTS)
    enable_testing()
    add_executable(step21_tests tests/test_parser.cpp)
    target_link_libraries(step21_tests PRIVATE step21::step21)
    add_test(NAME step21_tests COMMAND step21_tests)

    add_executable(step21_chunk_tests tests/test_chunking.cpp)
    target_link_libraries(step21_chunk_tests PRIVATE step21::step21)
    add_test(NAME step21_chunk_tests COMMAND step21_chunk_tests)

    add_executable(step21_fuzz_stress tests/test_fuzz_stress.cpp)
    target_link_libraries(step21_fuzz_stress PRIVATE step21::step21)
    add_test(NAME step21_fuzz_stress COMMAND step21_fuzz_stress)
endif()

if(STEP21_BUILD_TOOLS)
    add_executable(step21_dump tools/step21_dump.cpp)
    target_link_libraries(step21_dump PRIVATE step21::step21)
endif()

if(STEP21_BUILD_FUZZER)
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=fuzzer")
    check_cxx_source_compiles([=[
        #include <cstddef>
        #include <cstdint>
        extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t*, std::size_t) { return 0; }
        int main() { return 0; }
    ]=] STEP21_HAVE_LIBFUZZER)
    unset(CMAKE_REQUIRED_FLAGS)

    add_executable(step21_fuzz fuzz/fuzz_parser.cpp)
    target_link_libraries(step21_fuzz PRIVATE step21::step21)
    if(STEP21_HAVE_LIBFUZZER)
        target_compile_options(step21_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
        target_link_options(step21_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    else()
        target_sources(step21_fuzz PRIVATE fuzz/fuzz_main.cpp)
    endif()
endif()

if(STEP21_BUILD_BENCHMARK)
    add_executable(step21_benchmark benchmark/step21_benchmark.cpp)
    target_link_libraries(step21_benchmark PRIVATE step21::step21)

    add_executable(step21_memory_benchmark benchmark/step21_memory.cpp)
    target_link_libraries(step21_memory_benchmark PRIVATE step21::step21)
endif()
