cmake_minimum_required(VERSION 3.16)
project(ps_e5c36981ef VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(persistent_reservations STATIC src/persistent_reservations.cpp)
add_library(persistent_reservations::persistent_reservations
            ALIAS persistent_reservations)
target_include_directories(
    persistent_reservations
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(persistent_reservations PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
        persistent_reservations
        PRIVATE -Wall -Wextra -Wconversion -Werror
    )
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(
        persistent_reservations_tests
        tests/test_persistent_reservations.cpp
    )
    target_link_libraries(
        persistent_reservations_tests
        PRIVATE persistent_reservations::persistent_reservations
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(
            persistent_reservations_tests
            PRIVATE -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(
        NAME persistent_reservations.unit
        COMMAND persistent_reservations_tests
    )
endif()

include(GNUInstallDirs)
install(
    TARGETS persistent_reservations
    EXPORT persistent_reservationsTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(
    EXPORT persistent_reservationsTargets
    NAMESPACE persistent_reservations::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/persistent_reservations
)
