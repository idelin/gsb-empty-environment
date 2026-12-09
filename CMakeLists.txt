cmake_minimum_required(VERSION 3.20)

if(APPLE AND NOT CMAKE_AR)
  set(_gsb_apple_ar_candidates
      /Library/Developer/CommandLineTools/usr/bin/ar
      /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/ar)
  foreach(_gsb_ar_candidate IN LISTS _gsb_apple_ar_candidates)
    if(EXISTS "${_gsb_ar_candidate}")
      set(CMAKE_AR "${_gsb_ar_candidate}" CACHE FILEPATH "Static library archiver" FORCE)
      get_filename_component(_gsb_ar_directory "${_gsb_ar_candidate}" DIRECTORY)
      if(EXISTS "${_gsb_ar_directory}/ranlib")
        set(CMAKE_RANLIB "${_gsb_ar_directory}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
      endif()
      break()
    endif()
  endforeach()
endif()

project(gsb_arrow_ipc CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(ARROW_IPC_BUILD_TESTS "Build streaming parser tests" ON)
option(ARROW_IPC_BUILD_BENCH "Build throughput benchmark" ON)
option(ARROW_IPC_ENABLE_SANITIZERS "Build with ASan and UBSan" OFF)

add_library(arrow_ipc_stream
  src/stream_parser.cpp
  src/dictionary_registry.cpp
  src/arrow_metadata.cpp
)

target_include_directories(arrow_ipc_stream PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

target_compile_options(arrow_ipc_stream PRIVATE
  -Wall -Wextra -Wpedantic -Wconversion -Wshadow
)

if(ARROW_IPC_ENABLE_SANITIZERS)
  target_compile_options(arrow_ipc_stream PUBLIC
    -fsanitize=address,undefined
    -fno-omit-frame-pointer
    -fno-sanitize-recover=all
  )
  target_link_options(arrow_ipc_stream PUBLIC
    -fsanitize=address,undefined
    -fno-omit-frame-pointer
    -fno-sanitize-recover=all
  )
endif()

include(GNUInstallDirs)
install(TARGETS arrow_ipc_stream
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/arrow_ipc DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(ARROW_IPC_BUILD_TESTS)
  enable_testing()

  add_executable(arrow_ipc_tests tests/test_stream_parser.cpp)
  target_link_libraries(arrow_ipc_tests PRIVATE arrow_ipc_stream)
  target_compile_options(arrow_ipc_tests PRIVATE
    -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  target_include_directories(arrow_ipc_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  add_test(NAME stream_parser_unit COMMAND arrow_ipc_tests)

  add_executable(arrow_ipc_stress tests/fuzz_stress.cpp)
  target_link_libraries(arrow_ipc_stress PRIVATE arrow_ipc_stream)
  target_compile_options(arrow_ipc_stress PRIVATE
    -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  target_include_directories(arrow_ipc_stress PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  add_test(NAME stream_parser_random_stress COMMAND arrow_ipc_stress)

  add_executable(arrow_ipc_fuzz tests/libfuzzer_stream.cpp)
  target_link_libraries(arrow_ipc_fuzz PRIVATE arrow_ipc_stream)
  target_compile_options(arrow_ipc_fuzz PRIVATE
    -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  target_include_directories(arrow_ipc_fuzz PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_compile_definitions(arrow_ipc_fuzz PRIVATE ARROW_IPC_FUZZER_STANDALONE=1)
endif()

if(ARROW_IPC_BUILD_BENCH)
  add_executable(arrow_ipc_bench bench/throughput.cpp)
  target_link_libraries(arrow_ipc_bench PRIVATE arrow_ipc_stream)
  target_compile_options(arrow_ipc_bench PRIVATE
    -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  target_include_directories(arrow_ipc_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_include_directories(arrow_ipc_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)

  add_executable(arrow_ipc_long_run tools/long_running.cpp)
  target_link_libraries(arrow_ipc_long_run PRIVATE arrow_ipc_stream)
  target_compile_options(arrow_ipc_long_run PRIVATE
    -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
  target_include_directories(arrow_ipc_long_run PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_include_directories(arrow_ipc_long_run PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
endif()
