cmake_minimum_required(VERSION 3.16)
project(moe_ep VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(moe STATIC src/moe.cpp)
add_library(moe::moe ALIAS moe)
target_include_directories(
    moe
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(moe PUBLIC cxx_std_17)

add_library(moe_header_only INTERFACE)
add_library(moe::header_only ALIAS moe_header_only)
set_target_properties(moe_header_only PROPERTIES EXPORT_NAME header_only)
target_include_directories(
    moe_header_only
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(moe_header_only INTERFACE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(MOE_WARNING_FLAGS -Wall -Wextra -Wconversion -Werror)
    target_compile_options(moe PRIVATE ${MOE_WARNING_FLAGS})
    target_compile_options(
        moe_header_only INTERFACE ${MOE_WARNING_FLAGS})
elseif(MSVC)
    target_compile_options(moe PRIVATE /W4 /WX)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(moe_tests tests/test_moe.cpp)
    target_link_libraries(moe_tests PRIVATE moe::moe)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(moe_tests PRIVATE ${MOE_WARNING_FLAGS})
    elseif(MSVC)
        target_compile_options(moe_tests PRIVATE /W4 /WX)
    endif()
    add_test(NAME moe_tests COMMAND moe_tests)
endif()

include(GNUInstallDirs)
install(TARGETS moe moe_header_only
        EXPORT moeTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT moeTargets
        FILE moeTargets.cmake
        NAMESPACE moe::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/moe)
