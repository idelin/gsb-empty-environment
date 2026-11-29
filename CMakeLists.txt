cmake_minimum_required(VERSION 3.16)
project(rvsec_security_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
  find_program(RVSEC_CLT_AR
    NAMES ar
    HINTS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH
  )
  find_program(RVSEC_CLT_RANLIB
    NAMES ranlib
    HINTS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH
  )
  if(RVSEC_CLT_AR AND RVSEC_CLT_RANLIB AND
     (NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
    set(CMAKE_AR "${RVSEC_CLT_AR}")
    set(CMAKE_RANLIB "${RVSEC_CLT_RANLIB}")
  endif()
endif()

add_library(rvsec_security_audit STATIC
  src/riscv_security_audit.cpp
)
add_library(rvsec::security_audit ALIAS rvsec_security_audit)

target_include_directories(rvsec_security_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(rvsec_security_audit PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(rvsec_security_audit PRIVATE /W4 /WX)
else()
  target_compile_options(rvsec_security_audit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(rvsec_security_audit_tests
    tests/test_riscv_security_audit.cpp
  )
  target_link_libraries(rvsec_security_audit_tests PRIVATE rvsec_security_audit)
  target_compile_features(rvsec_security_audit_tests PRIVATE cxx_std_17)
  if(MSVC)
    target_compile_options(rvsec_security_audit_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(rvsec_security_audit_tests PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
  add_test(NAME rvsec_security_audit_tests
           COMMAND rvsec_security_audit_tests)
endif()

install(TARGETS rvsec_security_audit
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
