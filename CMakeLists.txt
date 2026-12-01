cmake_minimum_required(VERSION 3.16)
project(vpc_gateway_verifier VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(vpc_gateway_verifier STATIC src/verifier.cpp)
target_include_directories(
    vpc_gateway_verifier
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(vpc_gateway_verifier PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(vpc_gateway_verifier PRIVATE /W4 /WX)
else()
    target_compile_options(
        vpc_gateway_verifier
        PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(vpc_gateway_verifier_tests tests/verifier_tests.cpp)
    target_link_libraries(vpc_gateway_verifier_tests PRIVATE
                          vpc_gateway_verifier)
    if(MSVC)
        target_compile_options(vpc_gateway_verifier_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(
            vpc_gateway_verifier_tests
            PRIVATE -Wall -Wextra -Wconversion -Werror)
    endif()
    add_test(NAME vpc_gateway_verifier_tests
             COMMAND vpc_gateway_verifier_tests)
endif()

install(TARGETS vpc_gateway_verifier
        ARCHIVE DESTINATION lib
        LIBRARY DESTINATION lib
        RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)
