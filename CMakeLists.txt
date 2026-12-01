cmake_minimum_required(VERSION 3.16)
project(w02_2d2b97ed53 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS sandbox images expose /usr/bin/ar as an xcode-select shim while
# the real Command Line Tools archiver is available directly.  Use it when
# present; normal Linux/developer environments continue to use PATH lookup.
if(APPLE)
    set(_EBPF_GUARD_CLTOOL_AR /Library/Developer/CommandLineTools/usr/bin/ar)
    set(_EBPF_GUARD_CLTOOL_RANLIB /Library/Developer/CommandLineTools/usr/bin/ranlib)
    if(EXISTS "${_EBPF_GUARD_CLTOOL_AR}")
        set(CMAKE_AR "${_EBPF_GUARD_CLTOOL_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_EBPF_GUARD_CLTOOL_RANLIB}")
        set(CMAKE_RANLIB "${_EBPF_GUARD_CLTOOL_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

add_library(ebpf_guard
    src/verifier.cpp
)
target_include_directories(ebpf_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(ebpf_guard PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()
add_executable(ebpf_guard_tests
    tests/test_verifier.cpp
)
target_link_libraries(ebpf_guard_tests PRIVATE ebpf_guard)
target_compile_options(ebpf_guard_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)
add_test(NAME ebpf_guard_unit_tests COMMAND ebpf_guard_tests)
