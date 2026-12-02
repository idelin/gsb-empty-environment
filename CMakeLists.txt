cmake_minimum_required(VERSION 3.16)
if(APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(SPNEGO_APPLE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(SPNEGO_APPLE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(spnego_gateway CXX)

if(SPNEGO_APPLE_AR)
    set(CMAKE_AR "${SPNEGO_APPLE_AR}")
    set(CMAKE_RANLIB "${SPNEGO_APPLE_RANLIB}")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(spnego STATIC
    src/spnego_der.cpp
    src/spnego_state.cpp
)

target_include_directories(spnego PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(spnego PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wshadow>
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive->
)

include(GNUInstallDirs)
install(TARGETS spnego
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/spnego DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

enable_testing()

add_executable(spnego_tests tests/test_spnego.cpp)
target_link_libraries(spnego_tests PRIVATE spnego)
target_compile_options(spnego_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wshadow>
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive->
)
add_test(NAME spnego_tests COMMAND spnego_tests)
