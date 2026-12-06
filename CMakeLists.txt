cmake_minimum_required(VERSION 3.16)

project(ciplus_sac VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Apple's /usr/bin/ar is an xcrun shim. In SDK-only environments it can fail
# even though the compiler's sibling archiver is fully functional.
if(APPLE)
  get_filename_component(_ciplus_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(_ciplus_compiler_dir "${_ciplus_compiler_real}" DIRECTORY)
  if(EXISTS "${_ciplus_compiler_dir}/ar")
    set(CMAKE_AR "${_ciplus_compiler_dir}/ar"
        CACHE FILEPATH "Static archiver" FORCE)
  endif()
  if(EXISTS "${_ciplus_compiler_dir}/ranlib")
    set(CMAKE_RANLIB "${_ciplus_compiler_dir}/ranlib"
        CACHE FILEPATH "Static library indexer" FORCE)
  endif()
endif()

add_library(ciplus_sac STATIC
  src/apdu.cpp
  src/channel.cpp
  src/crypto.cpp
  src/error.cpp
  src/sac.cpp
)
add_library(CIplus::SAC ALIAS ciplus_sac)

target_include_directories(ciplus_sac
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(ciplus_sac PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(ciplus_sac PRIVATE /W4 /permissive-)
else()
  target_compile_options(ciplus_sac PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(ciplus_sac_tests tests/test_ciplus_sac.cpp)
  target_link_libraries(ciplus_sac_tests PRIVATE CIplus::SAC)
  target_compile_features(ciplus_sac_tests PRIVATE cxx_std_17)
  if(MSVC)
    target_compile_options(ciplus_sac_tests PRIVATE /W4 /permissive-)
  else()
    target_compile_options(ciplus_sac_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME ciplus_sac_tests COMMAND ciplus_sac_tests)
endif()

install(TARGETS ciplus_sac ARCHIVE DESTINATION lib)
install(DIRECTORY include/ciplus/ DESTINATION include/ciplus)
