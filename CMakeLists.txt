cmake_minimum_required(VERSION 3.16)

if(APPLE)
    # Some CI images expose the command-line tools without configuring
    # xcode-select. /usr/bin/ar is then a shim that fails, while the real
    # toolchain binaries remain available at the standard CLT location.
    find_program(ICC_VALIDATOR_AR
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    find_program(ICC_VALIDATOR_RANLIB
        NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(ICC_VALIDATOR_AR)
        set(CMAKE_AR "${ICC_VALIDATOR_AR}" CACHE FILEPATH "" FORCE)
    endif()
    if(ICC_VALIDATOR_RANLIB)
        set(CMAKE_RANLIB "${ICC_VALIDATOR_RANLIB}" CACHE FILEPATH "" FORCE)
    endif()
endif()

project(icc_validator VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(icc_validator STATIC
    src/icc_validator.cpp
)
add_library(icc::validator ALIAS icc_validator)

target_include_directories(icc_validator
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(icc_validator PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(icc_validator PRIVATE /W4 /WX)
else()
    target_compile_options(icc_validator PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

set_target_properties(icc_validator PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    OUTPUT_NAME icc_validator
)

include(GNUInstallDirs)
install(TARGETS icc_validator
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(FILES include/icc_validator.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

include(CTest)

if(BUILD_TESTING)
    add_executable(icc_validator_tests
        tests/test_icc_validator.cpp
    )
    target_link_libraries(icc_validator_tests PRIVATE icc_validator)
    target_compile_features(icc_validator_tests PRIVATE cxx_std_17)

    if(MSVC)
        target_compile_options(icc_validator_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(icc_validator_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME icc_validator_tests COMMAND icc_validator_tests)
endif()
