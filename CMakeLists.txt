cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR)
  find_program(PDBX_APPLE_AR
    NAMES ar
    HINTS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH
  )
  if(PDBX_APPLE_AR)
    set(CMAKE_AR "${PDBX_APPLE_AR}" CACHE FILEPATH "Archive manager" FORCE)
    find_program(PDBX_APPLE_RANLIB
      NAMES ranlib
      HINTS /Library/Developer/CommandLineTools/usr/bin
      NO_DEFAULT_PATH
    )
    if(PDBX_APPLE_RANLIB)
      set(CMAKE_RANLIB "${PDBX_APPLE_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

project(w12_7b6c9a5123 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(PDBX_STAR_BUILD_TESTS "Build PDBx STAR tests" ON)

add_library(pdbx_star STATIC
  src/star_parser.cpp
)
add_library(pdbx_star::pdbx_star ALIAS pdbx_star)

target_include_directories(pdbx_star PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(pdbx_star PUBLIC cxx_std_20)
set_target_properties(pdbx_star PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(pdbx_star PRIVATE
    -Wall -Wextra -Wpedantic
  )
endif()

add_executable(star_decode tools/star_decode.cpp)
target_link_libraries(star_decode PRIVATE pdbx_star::pdbx_star)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(star_decode PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(star_bench tools/star_bench.cpp)
target_link_libraries(star_bench PRIVATE pdbx_star::pdbx_star)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(star_bench PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(star_link_example examples/link_example.cpp)
target_link_libraries(star_link_example PRIVATE pdbx_star::pdbx_star)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(star_link_example PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(PDBX_STAR_BUILD_TESTS)
  enable_testing()

  add_executable(star_tests tests/test_star_parser.cpp)
  target_link_libraries(star_tests PRIVATE pdbx_star::pdbx_star)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(star_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME star_parser_tests COMMAND star_tests)

  add_test(
    NAME star_cli_smoke
    COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.sh
            $<TARGET_FILE:star_decode>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/sample.cif
  )
endif()

include(GNUInstallDirs)
install(TARGETS pdbx_star
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/pdbx
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(TARGETS star_decode star_bench
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
