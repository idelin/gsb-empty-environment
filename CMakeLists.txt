cmake_minimum_required(VERSION 3.16)
project(wf2q_scheduler VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(WF2Q_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

set(WF2Q_WARNING_FLAGS -Wall -Wextra -Wconversion)
if(WF2Q_WARNINGS_AS_ERRORS)
    list(APPEND WF2Q_WARNING_FLAGS -Werror)
endif()

add_library(wf2q STATIC src/wf2q_scheduler.cpp)
add_library(wf2q::wf2q ALIAS wf2q)
target_include_directories(wf2q
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(wf2q PUBLIC cxx_std_17)
target_compile_options(wf2q PRIVATE ${WF2Q_WARNING_FLAGS})

include(CTest)
if(BUILD_TESTING)
    add_executable(wf2q_tests tests/test_wf2q.cpp)
    target_link_libraries(wf2q_tests PRIVATE wf2q::wf2q)
    target_compile_options(wf2q_tests PRIVATE ${WF2Q_WARNING_FLAGS})
    add_test(NAME wf2q.unit COMMAND wf2q_tests)
endif()

install(TARGETS wf2q EXPORT wf2qTargets ARCHIVE DESTINATION lib)
install(FILES include/wf2q_scheduler.hpp DESTINATION include)
install(EXPORT wf2qTargets NAMESPACE wf2q:: DESTINATION lib/cmake/wf2q)
