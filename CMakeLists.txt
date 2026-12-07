cmake_minimum_required(VERSION 3.16)
project(w08_2e2f81abce CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS sandboxes ship the Command Line Tools but leave xcode-select
# pointing at a missing Xcode, so /usr/bin/ar is a failing shim. Prefer the
# real archiver shipped alongside the compiler when the default one is the
# xcode shim.
if(APPLE)
  find_program(_LJBC_REAL_AR ar
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
  if(_LJBC_REAL_AR AND (NOT CMAKE_AR OR CMAKE_AR MATCHES "/usr/bin/ar$"))
    set(CMAKE_AR "${_LJBC_REAL_AR}" CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
      set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
          CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ljbcscan STATIC
  src/ljbc_scan.cpp
)
target_include_directories(ljbcscan PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(ljbcscan PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow
)

add_executable(ljbc-scan tools/ljbc_scan_cli.cpp)
target_link_libraries(ljbc-scan PRIVATE ljbcscan)
target_compile_options(ljbc-scan PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_executable(ljbc-tests
  tests/test_ljbc.cpp
)
target_include_directories(ljbc-tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(ljbc-tests PRIVATE ljbcscan)
target_compile_options(ljbc-tests PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow
)

add_test(NAME unit_tests COMMAND ljbc-tests)

# Optional corpus generator (regenerates tests/corpus/*.bin).
add_executable(ljbc-make-corpus tests/make_corpus.cpp)
target_include_directories(ljbc-make-corpus PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(ljbc-make-corpus PRIVATE -Wall -Wextra -Wpedantic)

add_executable(ljbc-fuzz tests/fuzz_smoke.cpp)
target_link_libraries(ljbc-fuzz PRIVATE ljbcscan)
target_compile_options(ljbc-fuzz PRIVATE -Wall -Wextra -Wpedantic)

add_test(
  NAME cli_corpus
  COMMAND /bin/bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_check.sh
          $<TARGET_FILE:ljbc-scan>
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus
)

add_test(
  NAME fuzz_smoke
  COMMAND ljbc-fuzz ${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus 50000
)
