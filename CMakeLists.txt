cmake_minimum_required(VERSION 3.16)
project(xrdc_arbiter VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/usr/bin/xcrun")
    execute_process(
        COMMAND /usr/bin/xcrun --find ar
        RESULT_VARIABLE XRDC_XCRUN_AR_RESULT
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT XRDC_XCRUN_AR_RESULT EQUAL 0)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
            set(CMAKE_AR
                "/Library/Developer/CommandLineTools/usr/bin/ar"
                CACHE FILEPATH "Archiver" FORCE)
        endif()
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB
                "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

add_library(xrdc STATIC
    src/xrdc.cpp
)
add_library(xrdc::xrdc ALIAS xrdc)

target_include_directories(xrdc
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(xrdc PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(xrdc PRIVATE /W4 /permissive-)
else()
    target_compile_options(xrdc PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(xrdc_tests
        tests/xrdc_tests.cpp
    )
    target_link_libraries(xrdc_tests PRIVATE xrdc::xrdc)
    if(MSVC)
        target_compile_options(xrdc_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(xrdc_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME xrdc_tests COMMAND xrdc_tests)
endif()

install(TARGETS xrdc
    EXPORT xrdcTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
install(EXPORT xrdcTargets
    NAMESPACE xrdc::
    DESTINATION lib/cmake/xrdc
)
