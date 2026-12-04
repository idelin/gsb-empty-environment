cmake_minimum_required(VERSION 3.16)
project(nvme_dhchap LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# On some macOS images /usr/bin/ar and /usr/bin/ranlib are xcode-select
# shims that fail when no Xcode.app is selected, even though the standalone
# Command Line Tools are installed.  Prefer the real CLT archiver when present.
if(APPLE)
  set(_nvme_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_nvme_clt_bin}/ar")
    set(CMAKE_AR "${_nvme_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
  endif()
  if(EXISTS "${_nvme_clt_bin}/ranlib")
    set(CMAKE_RANLIB "${_nvme_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

option(NVME_DHCHAP_BUILD_TESTS "Build unit tests" ON)
option(NVME_DHCHAP_BUILD_EXAMPLES "Build examples" ON)

add_library(nvme_dhchap STATIC
  src/nvme_dhchap.cpp
  src/crypto_sha.cpp
  src/bigint.cpp
  src/software_crypto.cpp
)

target_include_directories(nvme_dhchap PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(nvme_dhchap PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(nvme_dhchap PRIVATE -Wall -Wextra -Wpedantic)
endif()

set_target_properties(nvme_dhchap PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)

if(NVME_DHCHAP_BUILD_TESTS)
  enable_testing()
  add_executable(nvme_dhchap_tests
    tests/test_main.cpp
    tests/test_crypto.cpp
    tests/test_codec.cpp
    tests/test_session.cpp
  )
  target_link_libraries(nvme_dhchap_tests PRIVATE nvme_dhchap)
  target_include_directories(nvme_dhchap_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(nvme_dhchap_tests PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME nvme_dhchap_unit COMMAND nvme_dhchap_tests)

  # Optional cross-check against the Node/OpenSSL vector generator.  The
  # generated header is checked in, so this is only run when node exists.
  find_program(NODE_EXECUTABLE node)
  if(NODE_EXECUTABLE)
    add_test(NAME nvme_dhchap_regen_vectors
      COMMAND ${NODE_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_vectors.js
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_vectors.hpp)
  endif()
endif()

if(NVME_DHCHAP_BUILD_EXAMPLES)
  add_executable(nvme_dhchap_basic_flow examples/basic_flow.cpp)
  target_link_libraries(nvme_dhchap_basic_flow PRIVATE nvme_dhchap)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(nvme_dhchap_basic_flow PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME nvme_dhchap_basic_flow COMMAND nvme_dhchap_basic_flow)
endif()

# Integration / installation support.
include(GNUInstallDirs)
install(TARGETS nvme_dhchap
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/nvme_dhchap
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
