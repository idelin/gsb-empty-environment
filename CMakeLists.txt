cmake_minimum_required(VERSION 3.16)
project(w08_a65876cabb CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mc88200
    src/cmmu.cpp
    include/mc88200/cmmu.hpp
    include/mc88200.hpp
)
target_include_directories(mc88200
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(mc88200 PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mc88200 PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(mc88200_tests tests/cmmu_tests.cpp)
target_link_libraries(mc88200_tests PRIVATE mc88200)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mc88200_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME mc88200_tests COMMAND mc88200_tests)

include(GNUInstallDirs)
install(TARGETS mc88200
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
