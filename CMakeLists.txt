cmake_minimum_required(VERSION 3.16)
project(w09_a02f450f9b CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
  if(CMAKE_AR STREQUAL "/usr/bin/ar" AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
  endif()
  if(CMAKE_RANLIB STREQUAL "/usr/bin/ranlib" AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

option(IMAGE_PACKING_BUILD_TESTS "Build image packing tests" ON)
option(IMAGE_PACKING_BUILD_BENCHMARK "Build image packing benchmark" ON)

enable_testing()

include(GNUInstallDirs)
find_package(Threads REQUIRED)

add_library(image_packing
  src/image_packing.cpp
)

target_include_directories(image_packing
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(image_packing PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(image_packing PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    $<$<NOT:$<CONFIG:Debug>>:-O3>
  )
elseif(MSVC)
  target_compile_options(image_packing PRIVATE /W4 /O2)
endif()

if(IMAGE_PACKING_BUILD_TESTS)
  add_executable(packing_tests tests/test_packing.cpp)
  target_link_libraries(packing_tests PRIVATE image_packing)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(packing_tests PRIVATE
      -Wall
      -Wextra
      -Wpedantic
      $<$<NOT:$<CONFIG:Debug>>:-O3>
    )
  elseif(MSVC)
    target_compile_options(packing_tests PRIVATE /W4 /O2)
  endif()
  add_test(NAME packing_correctness COMMAND packing_tests)
endif()

if(IMAGE_PACKING_BUILD_BENCHMARK)
  add_executable(packing_benchmark bench/packing_benchmark.cpp)
  target_link_libraries(packing_benchmark PRIVATE image_packing)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(packing_benchmark PRIVATE
      -Wall
      -Wextra
      -Wpedantic
      $<$<NOT:$<CONFIG:Debug>>:-O3>
    )
  elseif(MSVC)
    target_compile_options(packing_benchmark PRIVATE /W4 /O2)
  endif()
endif()

if(IMAGE_PACKING_BUILD_BENCHMARK)
  add_test(NAME packing_benchmark_acceptance
    COMMAND packing_benchmark --images 384 --iterations 5 --threads 0 --check
  )
  set_tests_properties(packing_benchmark_acceptance PROPERTIES TIMEOUT 180)
endif()

install(TARGETS image_packing
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(DIRECTORY include/gsb DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
