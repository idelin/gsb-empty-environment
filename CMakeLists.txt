cmake_minimum_required(VERSION 3.20)
project(rtcm_stream_audit VERSION 1.0.0 LANGUAGES CXX)

if(APPLE)
  # Some headless macOS sessions provide clang through a wrapper while
  # /usr/bin/ar and /usr/bin/ranlib still try to invoke xcode-select.
  set(_rtcm_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_rtcm_clt_bin}/ar")
    set(CMAKE_AR "${_rtcm_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "${_rtcm_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
  endif()
  if(EXISTS "${_rtcm_clt_bin}/ld")
    set(CMAKE_LINKER "${_rtcm_clt_bin}/ld" CACHE FILEPATH "Linker" FORCE)
  endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(rtcm_stream
  src/rtcm_decoder.cpp
)
add_library(rtcm_stream::rtcm_stream ALIAS rtcm_stream)

target_include_directories(rtcm_stream
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(rtcm_stream PUBLIC cxx_std_20)

add_executable(rtcm_audit tools/rtcm_audit.cpp)
target_link_libraries(rtcm_audit PRIVATE rtcm_stream)

install(TARGETS rtcm_stream EXPORT rtcm_stream_targets
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
install(EXPORT rtcm_stream_targets
  NAMESPACE rtcm_stream::
  DESTINATION lib/cmake/rtcm_stream
)

include(CTest)
if(BUILD_TESTING)
  add_executable(rtcm_stream_tests tests/rtcm_stream_tests.cpp)
  target_link_libraries(rtcm_stream_tests PRIVATE rtcm_stream)
  add_test(NAME rtcm_stream_tests COMMAND rtcm_stream_tests)

  add_executable(rtcm_stream_bench tools/rtcm_bench.cpp)
  target_link_libraries(rtcm_stream_bench PRIVATE rtcm_stream)
endif()
