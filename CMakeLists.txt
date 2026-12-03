cmake_minimum_required(VERSION 3.16)

# Some macOS sandbox images ship /usr/bin/ar and /usr/bin/ranlib as
# xcode-select shims that fail with "No developer tools were found" when no
# active developer directory is configured, while the real Command Line
# Tools binaries under /Library/Developer/CommandLineTools work. Probe for a
# functional archiver so a plain `cmake -S . -B build && cmake --build build`
# succeeds. Set -DCMAKE_AR=... to override.
if(APPLE AND NOT CMAKE_AR)
  set(_nas5g_ar_candidates
      "/Library/Developer/CommandLineTools/usr/bin/ar"
      "/opt/homebrew/bin/ar"
      "/usr/bin/ar")
  set(_nas5g_probe_dir "${CMAKE_BINARY_DIR}/ar-probe")
  file(MAKE_DIRECTORY "${_nas5g_probe_dir}")
  file(WRITE "${_nas5g_probe_dir}/probe.txt" "nas5g archiver probe\n")
  foreach(_nas5g_ar_candidate IN LISTS _nas5g_ar_candidates)
    if(EXISTS "${_nas5g_ar_candidate}")
      execute_process(
          COMMAND "${_nas5g_ar_candidate}" rcs
                  "${_nas5g_probe_dir}/probe.a"
                  "${_nas5g_probe_dir}/probe.txt"
          RESULT_VARIABLE _nas5g_ar_rc
          OUTPUT_QUIET ERROR_QUIET)
      if(_nas5g_ar_rc EQUAL 0 AND EXISTS "${_nas5g_probe_dir}/probe.a")
        set(CMAKE_AR "${_nas5g_ar_candidate}" CACHE FILEPATH "Archiver" FORCE)
        get_filename_component(_nas5g_ar_dir "${_nas5g_ar_candidate}" DIRECTORY)
        if(EXISTS "${_nas5g_ar_dir}/ranlib")
          set(CMAKE_RANLIB "${_nas5g_ar_dir}/ranlib" CACHE FILEPATH "Ranlib"
              FORCE)
        endif()
        message(STATUS "nas5g: using archiver ${_nas5g_ar_candidate}")
        break()
      endif()
    endif()
  endforeach()
endif()

project(nas5g_security VERSION 1.0.0 LANGUAGES CXX)

# Zero external dependency 5G NAS (TS 24.501) security verification library.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(NAS5G_BUILD_TESTS "Build nas5g unit tests" ON)
option(NAS5G_BUILD_EXAMPLES "Build nas5g examples" ON)

add_library(nas5g STATIC
  src/types.cpp
  src/aes.cpp
  src/cmac.cpp
  src/eia2.cpp
  src/nea2.cpp
  src/count_tracker.cpp
  src/message.cpp
  src/policy.cpp
  src/context.cpp
  src/builder.cpp
  src/verifier.cpp
)

target_include_directories(nas5g PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_compile_options(nas5g PRIVATE -Wall -Wextra -Wpedantic)
set_target_properties(nas5g PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(NAS5G_BUILD_TESTS)
  enable_testing()
  add_executable(nas5g_tests
    tests/main.cpp
    tests/test_crypto.cpp
    tests/test_message.cpp
    tests/test_count.cpp
    tests/test_integrity.cpp
    tests/test_policy_downgrade.cpp
    tests/test_pipeline.cpp
  )
  target_link_libraries(nas5g_tests PRIVATE nas5g)
  target_compile_options(nas5g_tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME nas5g_unit_tests COMMAND nas5g_tests)
endif()

if(NAS5G_BUILD_EXAMPLES)
  add_executable(nas5g_demo examples/basic_verify.cpp)
  target_link_libraries(nas5g_demo PRIVATE nas5g)
  target_compile_options(nas5g_demo PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME nas5g_demo COMMAND nas5g_demo)
endif()

include(GNUInstallDirs)
install(TARGETS nas5g ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/nas5g DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
