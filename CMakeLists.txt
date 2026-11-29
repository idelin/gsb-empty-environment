cmake_minimum_required(VERSION 3.16)

project(ext4_htree_audit VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ext4_htree_audit STATIC
    src/audit.cpp
    src/crc32c.cpp
    src/dirhash.cpp
)
add_library(ext4_htree_audit::ext4_htree_audit ALIAS ext4_htree_audit)

target_compile_features(ext4_htree_audit PUBLIC cxx_std_17)

target_include_directories(ext4_htree_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_options(ext4_htree_audit
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

install(TARGETS ext4_htree_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

include(CTest)
if(BUILD_TESTING)
    add_executable(ext4_htree_audit_tests tests/audit_tests.cpp)
    target_link_libraries(ext4_htree_audit_tests PRIVATE ext4_htree_audit)
    target_compile_options(ext4_htree_audit_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    add_test(NAME ext4_htree_audit_tests COMMAND ext4_htree_audit_tests)
endif()
