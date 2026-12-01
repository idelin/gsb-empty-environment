cmake_minimum_required(VERSION 3.16)

project(wiscdb_value_log VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WISCDB_BUILD_TESTS "Build the Value Log test suite" ON)
option(WISCDB_BUILD_EXAMPLES "Build small usage examples" ON)
option(WISCDB_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_library(wiscdb
    src/crc32c.cpp
    src/vlog.cpp
    src/meta_journal.cpp
    src/kv_store.cpp
)

target_include_directories(wiscdb
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(wiscdb PUBLIC cxx_std_17)
set_target_properties(wiscdb PROPERTIES CXX_EXTENSIONS OFF)

if(MSVC)
    target_compile_options(wiscdb PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(wiscdb PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -Wpedantic
    )
endif()

find_package(Threads REQUIRED)
target_link_libraries(wiscdb PUBLIC Threads::Threads)

if(WISCDB_ENABLE_SANITIZERS AND NOT MSVC)
    target_compile_options(wiscdb PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(wiscdb PUBLIC -fsanitize=address,undefined)
endif()

if(WISCDB_BUILD_TESTS)
    enable_testing()

    add_executable(wiscdb_tests
        tests/test_main.cpp
        tests/test_crc32c.cpp
        tests/test_vlog.cpp
        tests/test_kv_store.cpp
        tests/test_concurrency.cpp
    )
    target_link_libraries(wiscdb_tests PRIVATE wiscdb)
    target_compile_features(wiscdb_tests PRIVATE cxx_std_17)
    set_target_properties(wiscdb_tests PROPERTIES CXX_EXTENSIONS OFF)

    if(MSVC)
        target_compile_options(wiscdb_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(wiscdb_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
            -Wpedantic
        )
    endif()

    add_test(NAME wiscdb_tests COMMAND wiscdb_tests)
    set_tests_properties(wiscdb_tests PROPERTIES TIMEOUT 120)
endif()

if(WISCDB_BUILD_EXAMPLES)
    add_executable(wiscdb_example examples/basic.cpp)
    target_link_libraries(wiscdb_example PRIVATE wiscdb)
    target_compile_features(wiscdb_example PRIVATE cxx_std_17)
    set_target_properties(wiscdb_example PROPERTIES CXX_EXTENSIONS OFF)

    if(MSVC)
        target_compile_options(wiscdb_example PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(wiscdb_example PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
            -Wpedantic
        )
    endif()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS wiscdb
    EXPORT wiscdbTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT wiscdbTargets
    FILE wiscdbTargets.cmake
    NAMESPACE wiscdb::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/wiscdb
)

configure_package_config_file(
    cmake/wiscdbConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/wiscdbConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/wiscdb
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/wiscdbConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/wiscdbConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/wiscdbConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/wiscdb
)
