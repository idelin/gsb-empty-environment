cmake_minimum_required(VERSION 3.16)
project(smmu_verify VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(smmu_verify STATIC
    src/smmu_verify.cpp
)

target_include_directories(smmu_verify
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(smmu_verify PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(smmu_verify PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(smmu_verify_tests
        tests/smmu_verify_tests.cpp
    )
    target_link_libraries(smmu_verify_tests PRIVATE smmu_verify)
    target_compile_features(smmu_verify_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(smmu_verify_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME smmu_verify_tests COMMAND smmu_verify_tests)
endif()
