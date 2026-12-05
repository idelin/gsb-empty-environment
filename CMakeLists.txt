cmake_minimum_required(VERSION 3.16)
project(ti_k3_hs_se_security LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS CI images have the CommandLineTools SDK but no selected
# xcode-select developer directory.  The /usr/bin/ar shim then fails even
# though the real archiver is present under the SDK root.
if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
    find_program(TI_K3_CLT_AR
        NAMES ar
        PATHS "/Library/Developer/CommandLineTools/usr/bin"
        NO_DEFAULT_PATH
    )
    if(TI_K3_CLT_AR)
        set(CMAKE_AR "${TI_K3_CLT_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
endif()
if(APPLE AND CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
    find_program(TI_K3_CLT_RANLIB
        NAMES ranlib
        PATHS "/Library/Developer/CommandLineTools/usr/bin"
        NO_DEFAULT_PATH
    )
    if(TI_K3_CLT_RANLIB)
        set(CMAKE_RANLIB "${TI_K3_CLT_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

add_library(ti_k3_security STATIC
    src/certificate.cpp
    src/der.cpp
    src/firmware.cpp
    src/fwl.cpp
    src/sha512.cpp
    src/verification.cpp
)
target_include_directories(ti_k3_security PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_options(ti_k3_security PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall;-Wextra;-Wpedantic>
)

option(TI_K3_BUILD_TESTS "Build unit tests" ON)
if(TI_K3_BUILD_TESTS)
    enable_testing()
    add_executable(ti_k3_security_tests tests/test_main.cpp)
    target_link_libraries(ti_k3_security_tests PRIVATE ti_k3_security)
    target_compile_options(ti_k3_security_tests PRIVATE
        $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall;-Wextra;-Wpedantic>
    )
    add_test(NAME ti_k3_security_tests COMMAND ti_k3_security_tests)
endif()
