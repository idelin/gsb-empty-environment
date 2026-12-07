cmake_minimum_required(VERSION 3.16)
project(mali_mmu_isolation LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MALI_MMU_BUILD_TESTS "Build the zero-dependency unit tests" ON)

find_package(Threads REQUIRED)

add_library(mali_mmu_isolation STATIC src/isolation.cpp)
add_library(MaliMmu::isolation ALIAS mali_mmu_isolation)

target_include_directories(
  mali_mmu_isolation
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(mali_mmu_isolation PUBLIC cxx_std_17)
target_link_libraries(mali_mmu_isolation PUBLIC Threads::Threads)

if(MALI_MMU_BUILD_TESTS)
  enable_testing()
  add_executable(mali_mmu_isolation_tests tests/test_isolation.cpp)
  target_link_libraries(mali_mmu_isolation_tests PRIVATE MaliMmu::isolation)
  add_test(NAME mali_mmu_isolation_tests
           COMMAND mali_mmu_isolation_tests)
endif()

include(GNUInstallDirs)
install(TARGETS mali_mmu_isolation
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
