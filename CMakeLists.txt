cmake_minimum_required(VERSION 3.16)
project(w01_8230a6b3a8 CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
endif()

add_library(vtd_sva_checker STATIC
    src/sva_checker.cpp
)
add_library(vtd::sva_checker ALIAS vtd_sva_checker)
target_include_directories(vtd_sva_checker
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(vtd_sva_checker PUBLIC cxx_std_17)
set_target_properties(vtd_sva_checker PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
    target_compile_options(vtd_sva_checker PRIVATE /W4 /WX)
else()
    target_compile_options(vtd_sva_checker PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(vtd_sva_checker_tests
        tests/test_sva_checker.cpp
    )
    target_link_libraries(vtd_sva_checker_tests PRIVATE vtd_sva_checker)

    if(MSVC)
        target_compile_options(vtd_sva_checker_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(vtd_sva_checker_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME vtd_sva_checker_tests COMMAND vtd_sva_checker_tests)
endif()

install(TARGETS vtd_sva_checker
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
