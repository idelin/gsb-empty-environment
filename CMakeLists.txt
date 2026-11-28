cmake_minimum_required(VERSION 3.16)
project(riscv_iommu_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(riscv_iommu_audit STATIC
    src/riscv_iommu_audit.cpp
)
target_include_directories(riscv_iommu_audit
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(riscv_iommu_audit PUBLIC cxx_std_17)
set_target_properties(riscv_iommu_audit PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(riscv_iommu_audit PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(riscv_iommu_audit_tests
        tests/test_riscv_iommu_audit.cpp
    )
    target_link_libraries(riscv_iommu_audit_tests
        PRIVATE riscv_iommu_audit
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(riscv_iommu_audit_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME riscv_iommu_audit_tests
             COMMAND riscv_iommu_audit_tests)
endif()

install(TARGETS riscv_iommu_audit
        ARCHIVE DESTINATION lib)
install(DIRECTORY include/
        DESTINATION include)
