cmake_minimum_required(VERSION 3.16)
project(ehframe_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    get_filename_component(_ehframe_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_ehframe_compiler_dir "${_ehframe_compiler_real}" DIRECTORY)
    if(EXISTS "${_ehframe_compiler_dir}/ar"
       AND (NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
        set(CMAKE_AR "${_ehframe_compiler_dir}/ar"
            CACHE FILEPATH "Archiver paired with the selected AppleClang compiler" FORCE)
    endif()
    if(EXISTS "${_ehframe_compiler_dir}/ranlib"
       AND (NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
        set(CMAKE_RANLIB "${_ehframe_compiler_dir}/ranlib"
            CACHE FILEPATH "Ranlib paired with the selected AppleClang compiler" FORCE)
    endif()
endif()

add_library(ehframe_audit STATIC src/ehframe_audit.cpp)
target_include_directories(ehframe_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(ehframe_audit PUBLIC cxx_std_17)
set_target_properties(ehframe_audit PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(MSVC)
    target_compile_options(ehframe_audit PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(ehframe_audit PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(ehframe_audit_tests tests/test_ehframe_audit.cpp)
    target_link_libraries(ehframe_audit_tests PRIVATE ehframe_audit)
    if(MSVC)
        target_compile_options(ehframe_audit_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(ehframe_audit_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME ehframe_audit_tests COMMAND ehframe_audit_tests)
endif()

install(TARGETS ehframe_audit
    ARCHIVE DESTINATION lib
    INCLUDES DESTINATION include
)
install(FILES include/ehframe_audit.hpp DESTINATION include)
