cmake_minimum_required(VERSION 3.16)
project(apk_signature_guard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(apk_signature_guard STATIC
  src/apk_signature_verifier.cpp
  src/sha256.cpp
)
add_library(apkguard::apk_signature_guard ALIAS apk_signature_guard)
set_target_properties(apk_signature_guard PROPERTIES
  POSITION_INDEPENDENT_CODE ON
)

target_include_directories(apk_signature_guard
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_features(apk_signature_guard PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(apk_signature_guard PRIVATE /W4 /WX /permissive-)
else()
  target_compile_options(apk_signature_guard PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
endif()

include(GNUInstallDirs)
install(TARGETS apk_signature_guard
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(FILES include/apk_signature_verifier.h
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

include(CTest)
if(BUILD_TESTING)
  add_executable(apk_signature_guard_tests
    tests/apk_signature_verifier_test.cpp
  )
  target_link_libraries(apk_signature_guard_tests PRIVATE
    apk_signature_guard
  )
  target_include_directories(apk_signature_guard_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
  )
  if(MSVC)
    target_compile_options(apk_signature_guard_tests PRIVATE
      /W4
      /WX
      /permissive-
    )
  else()
    target_compile_options(apk_signature_guard_tests PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
  add_test(NAME apk_signature_guard_tests
           COMMAND apk_signature_guard_tests)
endif()
