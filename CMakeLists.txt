cmake_minimum_required(VERSION 3.16)

# In minimal macOS sandboxes, /usr/bin/ar may be an xcode-select shim even
# though the Command Line Tools archiver is available directly.  Select the
# real tool before project() so generated static-library rules do not use the
# shim.  On other platforms CMake performs its normal tool discovery.
if(APPLE)
    foreach(_gsb_toolchain_bin
        "/Library/Developer/CommandLineTools/usr/bin"
        "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin"
    )
        if(EXISTS "${_gsb_toolchain_bin}/ar")
            set(CMAKE_AR "${_gsb_toolchain_bin}/ar"
                CACHE FILEPATH "Static library archiver" FORCE)
            if(EXISTS "${_gsb_toolchain_bin}/ranlib")
                set(CMAKE_RANLIB "${_gsb_toolchain_bin}/ranlib"
                    CACHE FILEPATH "Static library ranlib" FORCE)
            endif()
            break()
        endif()
    endforeach()
endif()

project(w03_578229f4d1 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gsb_capability STATIC
    src/capability_system.cpp
)

target_include_directories(gsb_capability PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_capability PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

add_executable(gsb_tests
    tests/test_capability.cpp
)

target_link_libraries(gsb_tests PRIVATE gsb_capability)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

enable_testing()
add_test(
    NAME cspace_cdt_unit_tests
    COMMAND gsb_tests
)
