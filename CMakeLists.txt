cmake_minimum_required(VERSION 3.16)
project(msix_audit_gateway LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some minimal macOS runner images expose /usr/bin/ar as an xcrun shim even
# though the toolchain's real archiver is present. Prefer the real binary.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
endif()

add_library(msixaudit STATIC
    src/audit.cpp
    src/blockmap.cpp
    src/hash.cpp
    src/inflate.cpp
    src/p7x.cpp
    src/util.cpp
    src/xml.cpp
    src/zip.cpp
)

target_include_directories(msixaudit
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(msixaudit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(msixaudit_tests tests/test_msix_audit.cpp)
target_link_libraries(msixaudit_tests PRIVATE msixaudit)
target_compile_options(msixaudit_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME msixaudit_tests COMMAND msixaudit_tests)
