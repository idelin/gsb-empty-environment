cmake_minimum_required(VERSION 3.16)
project(w03_0f89804045 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On some macOS sandboxes the /usr/bin/ar and /usr/bin/ranlib stubs fail
# because no active developer directory is selected, while the real binaries
# shipped with the Command Line Tools work directly. Prefer them when the
# default tool would resolve to the broken stubs.
if(APPLE)
    if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "ar" OR CMAKE_AR STREQUAL "/usr/bin/ar")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
            set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
                CACHE FILEPATH "Static library archiver" FORCE)
        endif()
    endif()
    if(NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "ranlib" OR
       CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Static library indexer" FORCE)
        endif()
    endif()
endif()

option(CFB_BUILD_TESTS "Build self-contained CFB inspector unit tests" ON)
option(CFB_BUILD_CLI "Build the cfb_inspect command line tool" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(cfb_inspector STATIC
    src/CfbInspector.cpp
)
target_include_directories(cfb_inspector PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(cfb_inspector PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(cfb_inspector PRIVATE /W4 /permissive-)
else()
    target_compile_options(cfb_inspector PRIVATE
        -Wall -Wextra -Wpedantic
    )
endif()

set_target_properties(cfb_inspector PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)

if(CFB_BUILD_CLI)
    add_executable(cfb_inspect tools/cfb_inspect.cpp)
    target_link_libraries(cfb_inspect PRIVATE cfb_inspector)
    if(MSVC)
        target_compile_options(cfb_inspect PRIVATE /W4)
    else()
        target_compile_options(cfb_inspect PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(CFB_BUILD_TESTS)
    enable_testing()
    add_executable(cfb_tests tests/test_cfb.cpp)
    target_link_libraries(cfb_tests PRIVATE cfb_inspector)
    target_include_directories(cfb_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    if(MSVC)
        target_compile_options(cfb_tests PRIVATE /W4)
    else()
        target_compile_options(cfb_tests PRIVATE
            -Wall -Wextra -Wpedantic
        )
    endif()
    add_test(NAME cfb_unit_tests COMMAND cfb_tests)
endif()

include(GNUInstallDirs)
install(TARGETS cfb_inspector
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES
    include/cfb/CfbInspector.h
    include/CfbInspector.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
