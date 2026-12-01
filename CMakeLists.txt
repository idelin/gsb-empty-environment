cmake_minimum_required(VERSION 3.16)

project(maglev_lb VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(MAGLEV_BUILD_TESTS "Build the Maglev unit tests" ON)

find_package(Threads REQUIRED)

add_library(maglev_lb
    src/connection_tracker.cpp
    src/flow.cpp
    src/load_balancer.cpp
    src/maglev_table.cpp
)
add_library(maglev::maglev_lb ALIAS maglev_lb)

target_compile_features(maglev_lb PUBLIC cxx_std_17)
set_target_properties(maglev_lb PROPERTIES
    CXX_EXTENSIONS OFF
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)
target_include_directories(maglev_lb
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(maglev_lb PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(maglev_lb PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

if(MAGLEV_BUILD_TESTS)
    enable_testing()
    add_executable(maglev_tests tests/maglev_tests.cpp)
    target_link_libraries(maglev_tests PRIVATE maglev::maglev_lb)
    target_compile_features(maglev_tests PRIVATE cxx_std_17)
    set_target_properties(maglev_tests PROPERTIES
        CXX_EXTENSIONS OFF
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(maglev_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME maglev_tests COMMAND maglev_tests)
endif()

install(TARGETS maglev_lb
    EXPORT maglevTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT maglevTargets
    FILE maglevTargets.cmake
    NAMESPACE maglev::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/maglev
)

configure_package_config_file(
    cmake/maglevConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/maglevConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/maglev
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/maglevConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/maglevConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/maglevConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/maglev
)
