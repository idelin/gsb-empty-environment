cmake_minimum_required(VERSION 3.16)

project(ps_aab62a7fbd VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MVCC_BUILD_TESTS "Build the MVCC engine test suite" ON)

add_library(mvcc
    src/clog.cpp
    src/engine.cpp
    src/heap.cpp
    src/multixact.cpp
    src/transaction.cpp
    src/visibility_map.cpp
)
add_library(pgmvcc ALIAS mvcc)

target_include_directories(mvcc
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(mvcc PUBLIC cxx_std_17)
target_compile_options(mvcc
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS mvcc EXPORT mvccTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT mvccTargets
    FILE mvccTargets.cmake
    NAMESPACE mvcc::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mvcc
)

configure_package_config_file(
    cmake/mvccConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/mvccConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mvcc
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/mvccConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/mvccConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/mvccConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mvcc
)

if(MVCC_BUILD_TESTS)
    enable_testing()
    add_executable(mvcc_tests tests/test_main.cpp)
    target_link_libraries(mvcc_tests PRIVATE mvcc)
    target_compile_options(mvcc_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    add_test(NAME mvcc_tests COMMAND mvcc_tests)
endif()
