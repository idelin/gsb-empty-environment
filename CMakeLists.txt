cmake_minimum_required(VERSION 3.16)
project(rack_sack LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rack_sack STATIC src/rack_sack.cpp)
target_include_directories(
    rack_sack
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_options(
    rack_sack
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

include(CTest)
if(BUILD_TESTING)
    add_executable(rack_sack_tests tests/rack_sack_tests.cpp)
    target_link_libraries(rack_sack_tests PRIVATE rack_sack)
    target_compile_options(
        rack_sack_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    add_test(NAME rack_sack_tests COMMAND rack_sack_tests)
endif()

include(GNUInstallDirs)
install(TARGETS rack_sack
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
