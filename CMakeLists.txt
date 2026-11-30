cmake_minimum_required(VERSION 3.16)

project(iscsi_transport VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(iscsi_transport STATIC
    src/cmd_sn_window.cpp
    src/codec.cpp
    src/pdu.cpp
    src/read_flow.cpp
    src/target_session.cpp
    src/write_flow.cpp
)
add_library(iscsi::transport ALIAS iscsi_transport)

target_include_directories(iscsi_transport
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(iscsi_transport PUBLIC cxx_std_17)

if (MSVC)
    target_compile_options(iscsi_transport PRIVATE /W4 /WX)
else()
    target_compile_options(iscsi_transport PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

include(CTest)

if (BUILD_TESTING)
    add_executable(iscsi_tests
        tests/test_main.cpp
        tests/test_codec.cpp
        tests/test_cmd_sn.cpp
        tests/test_read.cpp
        tests/test_session.cpp
        tests/test_write.cpp
    )
    target_link_libraries(iscsi_tests PRIVATE iscsi::transport)
    target_compile_features(iscsi_tests PRIVATE cxx_std_17)
    if (MSVC)
        target_compile_options(iscsi_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(iscsi_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME iscsi_tests COMMAND iscsi_tests)
endif()

include(GNUInstallDirs)
install(TARGETS iscsi_transport
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/iscsi DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
