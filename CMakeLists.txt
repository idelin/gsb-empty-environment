cmake_minimum_required(VERSION 3.16)
project(w07_8d7fa88f77 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Headless macOS images with only the Command Line Tools can select the
# /usr/bin/ar and /usr/bin/ranlib xcode-select stubs, which fail at archive
# time because no active developer directory is configured.  When that
# stub is selected but the real CLT archive tools exist, use them directly.
if(APPLE)
    set(_viommu_clt_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_viommu_clt_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_viommu_clt_ar}" AND CMAKE_AR MATCHES "(^|/)usr/bin/ar$")
        set(CMAKE_AR "${_viommu_clt_ar}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_viommu_clt_ranlib}" AND CMAKE_RANLIB MATCHES "(^|/)usr/bin/ranlib$")
        set(CMAKE_RANLIB "${_viommu_clt_ranlib}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

option(VIRTIO_IOMMU_BUILD_TESTS "Build virtio-iommu unit tests" ON)

add_library(virtio_iommu STATIC
    src/controller.cpp
    src/wire.cpp
)

target_include_directories(virtio_iommu PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(virtio_iommu PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

add_executable(virtio_iommu_example
    examples/quickstart.cpp
)
target_link_libraries(virtio_iommu_example PRIVATE virtio_iommu)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(virtio_iommu_example PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

if(VIRTIO_IOMMU_BUILD_TESTS)
    enable_testing()

    add_executable(virtio_iommu_tests
        tests/test_virtio_iommu.cpp
    )

    target_link_libraries(virtio_iommu_tests PRIVATE virtio_iommu)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(virtio_iommu_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
        )
    endif()

    add_test(NAME virtio_iommu_unit_tests
             COMMAND virtio_iommu_tests)

    add_test(NAME virtio_iommu_example
             COMMAND virtio_iommu_example)
endif()
