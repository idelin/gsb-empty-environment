cmake_minimum_required(VERSION 3.16)
project(w01_03c9953f98 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
  endif()
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

add_library(seccomp_verify STATIC src/seccomp_verify.cpp)
target_include_directories(seccomp_verify PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(seccomp_verify PRIVATE
  -Wall -Wextra -Wconversion -Werror)

add_executable(seccomp_verify_tests tests/test_seccomp_verify.cpp)
target_link_libraries(seccomp_verify_tests PRIVATE seccomp_verify)
target_compile_options(seccomp_verify_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_test(NAME seccomp_verify_tests COMMAND seccomp_verify_tests)
