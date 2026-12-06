cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR)
  find_program(KT11C_COMMAND_LINE_TOOLS_AR
    NAMES ar
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH
  )
  if(KT11C_COMMAND_LINE_TOOLS_AR)
    set(CMAKE_AR "${KT11C_COMMAND_LINE_TOOLS_AR}" CACHE FILEPATH
        "Archiver used by the KT11-C build" FORCE)
    find_program(KT11C_COMMAND_LINE_TOOLS_RANLIB
      NAMES ranlib
      PATHS /Library/Developer/CommandLineTools/usr/bin
      NO_DEFAULT_PATH
    )
    if(KT11C_COMMAND_LINE_TOOLS_RANLIB)
      set(CMAKE_RANLIB "${KT11C_COMMAND_LINE_TOOLS_RANLIB}" CACHE FILEPATH
          "Ranlib used by the KT11-C build" FORCE)
    endif()
  endif()
endif()

project(w07_5fe2db7b04 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_library(kt11c STATIC
  src/kt11c.cpp
)
target_include_directories(kt11c PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_options(kt11c PRIVATE
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wpedantic>
)

enable_testing()

add_executable(kt11c_tests
  tests/test_kt11c.cpp
)
target_link_libraries(kt11c_tests PRIVATE kt11c)
target_compile_options(kt11c_tests PRIVATE
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wpedantic>
)

add_test(NAME kt11c_core COMMAND kt11c_tests)

add_executable(kt11c_quickstart
  examples/quickstart.cpp
)
target_link_libraries(kt11c_quickstart PRIVATE kt11c)
target_compile_options(kt11c_quickstart PRIVATE
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wpedantic>
)
