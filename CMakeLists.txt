cmake_minimum_required(VERSION 3.16)
project(ps_0e121e9cec CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(vtd_slpt src/slpt.cpp)
add_library(vtd::slpt ALIAS vtd_slpt)
target_compile_features(vtd_slpt PUBLIC cxx_std_17)

target_include_directories(vtd_slpt
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_options(vtd_slpt PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

include(GNUInstallDirs)
install(TARGETS vtd_slpt
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

include(CTest)
if(BUILD_TESTING)
    add_executable(vtd_slpt_tests tests/test_slpt.cpp)
    target_link_libraries(vtd_slpt_tests PRIVATE vtd::slpt)
    target_compile_options(vtd_slpt_tests PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
    add_test(NAME vtd_slpt_tests COMMAND vtd_slpt_tests)

    add_executable(vtd_slpt_model_tests tests/test_model.cpp)
    target_link_libraries(vtd_slpt_model_tests PRIVATE vtd::slpt)
    target_compile_options(vtd_slpt_model_tests PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
    add_test(NAME vtd_slpt_model_tests COMMAND vtd_slpt_model_tests)
endif()
