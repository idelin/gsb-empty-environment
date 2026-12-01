cmake_minimum_required(VERSION 3.16)
project(w02_70d8fe374c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The macOS command-line-tools shim can fail when Xcode is not selected,
# even though the standalone ar/ranlib binaries are available.
if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
  find_program(PCIE_IDE_AR NAMES ar
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
  if(PCIE_IDE_AR)
    set(CMAKE_AR "${PCIE_IDE_AR}" CACHE FILEPATH "Archiver" FORCE)
  endif()
endif()
if(APPLE AND CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
  find_program(PCIE_IDE_RANLIB NAMES ranlib
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
  if(PCIE_IDE_RANLIB)
    set(CMAKE_RANLIB "${PCIE_IDE_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

add_library(pcie_ide
  src/ide.cpp
)
target_include_directories(pcie_ide PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_compile_features(pcie_ide PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(pcie_ide PRIVATE /W4 /WX)
else()
  target_compile_options(pcie_ide PRIVATE
    -Wall -Wextra -Wconversion -Werror
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(pcie_ide_tests
    tests/ide_tests.cpp
  )
  target_link_libraries(pcie_ide_tests PRIVATE pcie_ide)
  target_compile_features(pcie_ide_tests PRIVATE cxx_std_17)
  if(MSVC)
    target_compile_options(pcie_ide_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(pcie_ide_tests PRIVATE
      -Wall -Wextra -Wconversion -Werror
    )
  endif()
  add_test(NAME pcie_ide_tests COMMAND pcie_ide_tests)
endif()
