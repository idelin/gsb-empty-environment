cmake_minimum_required(VERSION 3.20)
project(w09_a2f1a583e0 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSB_BUILD_TESTS "Build incremental parser tests" ON)
option(GSB_BUILD_MODULE_SMOKE "Build the C++20 named-module smoke test" ON)
option(GSB_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(GSB_ENABLE_SANITIZERS)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(gsb_sexpr INTERFACE)
target_include_directories(gsb_sexpr INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(gsb_sexpr INTERFACE cxx_std_20)

add_executable(sexpr_dump tools/sexpr_dump.cpp)
target_link_libraries(sexpr_dump PRIVATE gsb_sexpr)

if(GSB_BUILD_TESTS)
  enable_testing()

  add_executable(test_incremental_sexpr tests/test_incremental_sexpr.cpp)
  target_link_libraries(test_incremental_sexpr PRIVATE gsb_sexpr)
  add_test(NAME incremental_sexpr COMMAND test_incremental_sexpr)

  add_executable(test_memory_check tests/memory_check.cpp)
  target_link_libraries(test_memory_check PRIVATE gsb_sexpr)
  add_test(NAME memory_allocation_balance COMMAND test_memory_check)

  if(GSB_BUILD_MODULE_SMOKE)
    if(CMAKE_GENERATOR MATCHES "Ninja")
      add_library(gsb_sexpr_module STATIC src/gsb_sexpr.cppm)
      target_include_directories(gsb_sexpr_module PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include")
      target_compile_features(gsb_sexpr_module PUBLIC cxx_std_20)
      target_compile_options(gsb_sexpr_module PUBLIC -fcxx-modules)
      set_target_properties(gsb_sexpr_module PROPERTIES CXX_SCAN_FOR_MODULES ON)

      add_executable(module_smoke tests/module_smoke.cpp)
      target_link_libraries(module_smoke PRIVATE gsb_sexpr_module)
      target_compile_options(module_smoke PRIVATE -fcxx-modules)
      add_test(NAME gsb_sexpr_module_smoke COMMAND module_smoke)
    else()
      add_test(NAME gsb_sexpr_module_smoke
        COMMAND "${CMAKE_COMMAND}"
          "-DGSB_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
          "-DGSB_BINARY_DIR=${CMAKE_BINARY_DIR}"
          "-DGSB_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_module_smoke.cmake")
    endif()
  endif()
endif()
