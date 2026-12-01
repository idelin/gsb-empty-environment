cmake_minimum_required(VERSION 3.16)

# Some macOS sandbox images place the xcode-select shim at /usr/bin/ar while
# the real Command Line Tools archiver lives under
# /Library/Developer/CommandLineTools/usr/bin. Prefer a directly runnable
# archiver before project() initializes CMAKE_AR. On Linux/other systems the
# hint path simply does not exist and the default toolchain is used.
if(APPLE)
    if(NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
            set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
                CACHE FILEPATH "Static archive archiver" FORCE)
        endif()
    endif()
    if(NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Archive indexer" FORCE)
        endif()
    endif()
endif()

project(w02_ea5f9e52c0 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The mandated zero-warning flag set is applied to the library itself.
set(MPGRE_STRICT_FLAGS -std=c++17 -Wall -Wextra -Wconversion -Werror)
set(MPGRE_WARNING_FLAGS -Wall -Wextra -Wconversion -Werror)

add_library(mpgre STATIC
    src/error.cpp
    src/checksum.cpp
    src/prefix.cpp
    src/replay.cpp
    src/authority.cpp
    src/verifier.cpp
)
target_include_directories(mpgre PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(mpgre PRIVATE ${MPGRE_STRICT_FLAGS})

add_executable(mpgre_tests
    tests/main.cpp
    tests/test_gre.cpp
    tests/test_mpls.cpp
    tests/test_inner.cpp
    tests/test_auth_replay.cpp
)
target_link_libraries(mpgre_tests PRIVATE mpgre)
target_compile_options(mpgre_tests PRIVATE ${MPGRE_WARNING_FLAGS})

add_executable(mpgre_check examples/mpgre_check.cpp)
target_link_libraries(mpgre_check PRIVATE mpgre)
target_compile_options(mpgre_check PRIVATE ${MPGRE_WARNING_FLAGS})

enable_testing()
add_test(NAME mpgre_unit_tests COMMAND mpgre_tests)
