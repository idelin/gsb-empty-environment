cmake_minimum_required(VERSION 3.16)
project(jbd2_journal VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(jbd2
  src/block_device.cpp
  src/crc32c.cpp
  src/internal.cpp
  src/journal.cpp
  src/recovery.cpp
)
add_library(jbd2::jbd2 ALIAS jbd2)
target_compile_features(jbd2 PUBLIC cxx_std_17)

target_include_directories(jbd2
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
  target_compile_options(jbd2 PRIVATE /W4 /WX)
else()
  target_compile_options(jbd2 PRIVATE
    -Wall -Wextra -Wconversion -Werror
  )
endif()

enable_testing()

add_executable(jbd2_tests tests/test_journal.cpp)
target_link_libraries(jbd2_tests PRIVATE jbd2)
if(MSVC)
  target_compile_options(jbd2_tests PRIVATE /W4 /WX)
else()
  target_compile_options(jbd2_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror
  )
endif()
add_test(NAME jbd2_tests COMMAND jbd2_tests)

include(GNUInstallDirs)
install(TARGETS jbd2 EXPORT jbd2Targets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT jbd2Targets
  FILE jbd2Targets.cmake
  NAMESPACE jbd2::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/jbd2
)
