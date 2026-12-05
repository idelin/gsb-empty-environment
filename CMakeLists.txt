cmake_minimum_required(VERSION 3.16)

# On some minimal macOS command-line environments /usr/bin/ar is an xcode-select
# shim. Prefer the real archiver shipped with Command Line Tools or Xcode when
# no explicit CMAKE_AR was supplied. This block is a no-op on other platforms.
if(APPLE AND NOT CMAKE_AR)
    set(_ia64_ar_candidates)
    if(DEFINED ENV{DEVELOPER_DIR} AND NOT "$ENV{DEVELOPER_DIR}" STREQUAL "")
        list(APPEND _ia64_ar_candidates "$ENV{DEVELOPER_DIR}/usr/bin/ar")
    endif()
    list(APPEND _ia64_ar_candidates
        "/Library/Developer/CommandLineTools/usr/bin/ar"
        "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/ar"
    )

    set(_ia64_preferred_ar "")
    foreach(_ia64_ar_path IN LISTS _ia64_ar_candidates)
        if(EXISTS "${_ia64_ar_path}" AND IS_EXECUTABLE "${_ia64_ar_path}")
            set(_ia64_preferred_ar "${_ia64_ar_path}")
            break()
        endif()
    endforeach()

    if(_ia64_preferred_ar)
        set(CMAKE_AR "${_ia64_preferred_ar}" CACHE FILEPATH "Static library archiver" FORCE)
        get_filename_component(_ia64_ar_directory "${_ia64_preferred_ar}" DIRECTORY)
        if(EXISTS "${_ia64_ar_directory}/ranlib")
            set(CMAKE_RANLIB "${_ia64_ar_directory}/ranlib" CACHE FILEPATH "Static library ranlib" FORCE)
        endif()
    endif()
endif()

project(w05_20ce605153 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(IA64_MEMORY_BUILD_TESTS "Build the ia64_memory unit test executable" ON)

add_library(ia64_memory STATIC
    src/ia64_memory.cpp
)
add_library(ia64_memory::ia64_memory ALIAS ia64_memory)

target_compile_features(ia64_memory PUBLIC cxx_std_17)
target_include_directories(ia64_memory PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if(MSVC)
    target_compile_options(ia64_memory PRIVATE /W4 /permissive-)
else()
    target_compile_options(ia64_memory PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS ia64_memory
    EXPORT ia64_memoryTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ia64_memory
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT ia64_memoryTargets
    NAMESPACE ia64_memory::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ia64_memory
)

if(IA64_MEMORY_BUILD_TESTS)
    enable_testing()

    add_executable(ia64_memory_tests
        tests/test_ia64_memory.cpp
    )
    target_link_libraries(ia64_memory_tests PRIVATE ia64_memory)

    if(MSVC)
        target_compile_options(ia64_memory_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(ia64_memory_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME ia64_memory_tests COMMAND ia64_memory_tests)
endif()
