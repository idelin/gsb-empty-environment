cmake_minimum_required(VERSION 3.16)

project(kyber_token_scheduler VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(kyber_token_scheduler STATIC
    src/kyber_token_scheduler.cpp
)

target_include_directories(kyber_token_scheduler
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(kyber_token_scheduler PUBLIC cxx_std_17)
target_link_libraries(kyber_token_scheduler PUBLIC Threads::Threads)

target_compile_options(kyber_token_scheduler
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

include(CTest)

include(GNUInstallDirs)

install(TARGETS kyber_token_scheduler
    EXPORT kyber_token_scheduler_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT kyber_token_scheduler_targets
    NAMESPACE kyber::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/kyber_token_scheduler
)

if(BUILD_TESTING)
    add_executable(kyber_token_scheduler_tests
        tests/test_scheduler.cpp
    )
    target_link_libraries(kyber_token_scheduler_tests
        PRIVATE kyber_token_scheduler
    )
    target_compile_options(kyber_token_scheduler_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    add_test(NAME kyber_token_scheduler_tests
             COMMAND kyber_token_scheduler_tests)
endif()
