cmake_minimum_required(VERSION 3.16)
project(ps_b1df9b0039 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(raid5_journal STATIC
  src/raid5/journal.cpp
  src/raid5/raid5_array.cpp
)
target_include_directories(raid5_journal PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_options(raid5_journal PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(raid5_journal PUBLIC Threads::Threads)

include(GNUInstallDirs)
install(TARGETS raid5_journal
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/raid5
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

enable_testing()
add_executable(raid5_tests tests/test_raid5.cpp)
target_link_libraries(raid5_tests PRIVATE raid5_journal)
target_compile_options(raid5_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME raid5_journal_tests COMMAND raid5_tests)
