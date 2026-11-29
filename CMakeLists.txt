cmake_minimum_required(VERSION 3.16)

project(rfc_cubic_hystart VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rfc_cubic_hystart
  src/cubic_hystart.cpp
)
add_library(rfc_cubic_hystart::rfc_cubic_hystart
  ALIAS rfc_cubic_hystart
)

target_compile_features(rfc_cubic_hystart PUBLIC cxx_std_17)
target_include_directories(rfc_cubic_hystart
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(rfc_cubic_hystart PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
endif()

include(GNUInstallDirs)
install(TARGETS rfc_cubic_hystart
  EXPORT rfc_cubic_hystart_targets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT rfc_cubic_hystart_targets
  FILE rfc_cubic_hystart_targets.cmake
  NAMESPACE rfc_cubic_hystart::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rfc_cubic_hystart
)

include(CTest)
if(BUILD_TESTING)
  add_executable(rfc_cubic_hystart_test
    tests/cubic_hystart_test.cpp
  )
  target_link_libraries(rfc_cubic_hystart_test
    PRIVATE rfc_cubic_hystart::rfc_cubic_hystart
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rfc_cubic_hystart_test PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
  add_test(NAME rfc_cubic_hystart_test
    COMMAND rfc_cubic_hystart_test
  )
endif()
