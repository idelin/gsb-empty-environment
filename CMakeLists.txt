cmake_minimum_required(VERSION 3.16)

project(tdx_vmm_validation VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TDX_VALIDATION_BUILD_TESTS "Build the self-contained unit tests" ON)
option(TDX_VALIDATION_BUILD_EXAMPLE "Build the embedding example" ON)

add_library(tdx_validation STATIC
    src/pamt.cpp
    src/sept.cpp
    src/validator.cpp
)
add_library(tdx::validation ALIAS tdx_validation)

target_include_directories(tdx_validation
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(tdx_validation PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(tdx_validation PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(tdx_validation PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)
if(TDX_VALIDATION_BUILD_TESTS AND BUILD_TESTING)
    add_executable(tdx_validation_tests tests/test_validator.cpp)
    target_link_libraries(tdx_validation_tests PRIVATE tdx::validation)
    if(NOT MSVC)
        target_compile_options(tdx_validation_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()
    add_test(NAME tdx_validation_tests COMMAND tdx_validation_tests)
endif()

if(TDX_VALIDATION_BUILD_EXAMPLE)
    add_executable(tdx_validation_example examples/basic_sequence.cpp)
    target_link_libraries(tdx_validation_example PRIVATE tdx::validation)
    if(NOT MSVC)
        target_compile_options(tdx_validation_example PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()
endif()

install(TARGETS tdx_validation
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
