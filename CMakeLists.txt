cmake_minimum_required(VERSION 3.16)

# When CXX points at a relocatable compiler toolchain, prefer its sibling
# binutils instead of a system wrapper that may depend on xcode-select.
if(NOT DEFINED CMAKE_AR AND DEFINED ENV{CXX})
  get_filename_component(_ext4_cxx_real "$ENV{CXX}" REALPATH)
  get_filename_component(_ext4_cxx_dir "${_ext4_cxx_real}" DIRECTORY)
  if(EXISTS "${_ext4_cxx_dir}/ar")
    set(CMAKE_AR "${_ext4_cxx_dir}/ar" CACHE FILEPATH
        "Archiver for the selected C++ toolchain")
  endif()
  if(EXISTS "${_ext4_cxx_dir}/ranlib")
    set(CMAKE_RANLIB "${_ext4_cxx_dir}/ranlib" CACHE FILEPATH
        "Ranlib for the selected C++ toolchain")
  endif()
endif()

project(ext4_safety_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ext4_safety_audit STATIC
  src/ext4_audit.cpp
)
add_library(ext4_safety_audit::ext4_safety_audit ALIAS ext4_safety_audit)

target_include_directories(ext4_safety_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
  target_compile_options(ext4_safety_audit PRIVATE /W4 /WX)
else()
  target_compile_options(ext4_safety_audit PRIVATE
    -Wall -Wextra -Wconversion -Werror
  )
endif()

include(CTest)

if(BUILD_TESTING)
  add_executable(ext4_safety_audit_tests
    tests/ext4_audit_tests.cpp
  )
  target_link_libraries(ext4_safety_audit_tests
    PRIVATE ext4_safety_audit
  )

  if(MSVC)
    target_compile_options(ext4_safety_audit_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(ext4_safety_audit_tests PRIVATE
      -Wall -Wextra -Wconversion -Werror
    )
  endif()

  add_test(NAME ext4_safety_audit_tests
    COMMAND ext4_safety_audit_tests
  )
endif()
