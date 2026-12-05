cmake_minimum_required(VERSION 3.16)
project(w06_aaac82cd87 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS CI images expose the compiler through a shim without a
# configured xcode-select path.  Prefer the CommandLineTools archiver when
# it is present so static library creation does not depend on xcrun.
if(APPLE)
    find_program(RSVP_AUTH_CLT_AR
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(RSVP_AUTH_CLT_AR)
        set(CMAKE_AR "${RSVP_AUTH_CLT_AR}" CACHE FILEPATH "" FORCE)
        find_program(RSVP_AUTH_CLT_RANLIB
            NAMES ranlib
            PATHS /Library/Developer/CommandLineTools/usr/bin
            NO_DEFAULT_PATH
        )
        if(RSVP_AUTH_CLT_RANLIB)
            set(CMAKE_RANLIB "${RSVP_AUTH_CLT_RANLIB}" CACHE FILEPATH "" FORCE)
        endif()
    endif()
endif()

add_library(rsvp_auth src/rsvp_auth.cpp)
add_library(rsvp_auth::rsvp_auth ALIAS rsvp_auth)
target_include_directories(rsvp_auth
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(rsvp_auth PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(rsvp_auth PRIVATE /W4 /permissive-)
else()
    target_compile_options(rsvp_auth PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(RSVP_AUTH_BUILD_TESTS "Build the RSVP authentication unit tests" ON)
if(RSVP_AUTH_BUILD_TESTS)
    enable_testing()
    add_executable(rsvp_auth_tests tests/test_rsvp_auth.cpp)
    target_link_libraries(rsvp_auth_tests PRIVATE rsvp_auth::rsvp_auth)
    if(MSVC)
        target_compile_options(rsvp_auth_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(rsvp_auth_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME rsvp_auth_tests COMMAND rsvp_auth_tests)
endif()

include(GNUInstallDirs)
install(TARGETS rsvp_auth
    EXPORT rsvp_auth_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
