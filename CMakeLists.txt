cmake_minimum_required(VERSION 3.16)
project(rviommu_security_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS CI images have CommandLineTools installed but xcode-select unset;
# in that state /usr/bin/ar and /usr/bin/ranlib are non-functional stubs.
if(APPLE)
    execute_process(
        COMMAND ${CMAKE_AR} --version
        RESULT_VARIABLE _rviommu_ar_probe
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT _rviommu_ar_probe EQUAL 0 AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "" FORCE)
    endif()
endif()

add_library(rviommu_audit STATIC src/audit.cpp)
target_include_directories(rviommu_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(rviommu_audit PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(rviommu_audit_tests tests/audit_test.cpp)
    target_link_libraries(rviommu_audit_tests PRIVATE rviommu_audit)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(rviommu_audit_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME rviommu_audit_tests COMMAND rviommu_audit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS rviommu_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
