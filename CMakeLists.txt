cmake_minimum_required(VERSION 3.16)

# Some headless macOS environments have an unconfigured xcode-select even
# though CommandLineTools is installed.  In that case CMake's default
# /usr/bin/c++ shim cannot run; prefer the real compiler when it exists.
if(APPLE AND NOT DEFINED CMAKE_CXX_COMPILER)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/clang++")
        set(CMAKE_CXX_COMPILER
            "/Library/Developer/CommandLineTools/usr/bin/clang++"
            CACHE FILEPATH "C++ compiler" FORCE)
    endif()
endif()

project(cv2x_1609_2_verifier VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CV2X_BUILD_TESTS "Build the unit tests" ON)
option(CV2X_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

add_library(cv2x1609 STATIC
    src/sha256.cpp
    src/geography.cpp
    src/base_types.cpp
    src/certificate.cpp
    src/signed_data.cpp
    src/verifier.cpp
)

target_include_directories(cv2x1609
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(cv2x1609 PUBLIC cxx_std_17)

if (MSVC)
    target_compile_options(cv2x1609 PRIVATE /W4)
else()
    target_compile_options(cv2x1609 PRIVATE -Wall -Wextra -Wpedantic)
endif()

if (CV2X_WARNINGS_AS_ERRORS)
    if (MSVC)
        target_compile_options(cv2x1609 PRIVATE /WX)
    else()
        target_compile_options(cv2x1609 PRIVATE -Werror)
    endif()
endif()

if (CV2X_BUILD_TESTS)
    enable_testing()

    add_executable(cv2x1609_tests
        tests/test_main.cpp
    )
    target_link_libraries(cv2x1609_tests PRIVATE cv2x1609)
    target_compile_features(cv2x1609_tests PRIVATE cxx_std_17)

    if (MSVC)
        target_compile_options(cv2x1609_tests PRIVATE /W4)
    else()
        target_compile_options(cv2x1609_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME cv2x1609_tests COMMAND cv2x1609_tests)
endif()

include(GNUInstallDirs)
install(TARGETS cv2x1609
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/cv2x
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
