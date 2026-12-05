cmake_minimum_required(VERSION 3.16)
project(w06_4929893370 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some headless macOS images expose /usr/bin/ar as an xcode-select shim even
# though the Command Line Tools archive tools are installed. Prefer the direct
# binaries so the static library can always be created.
if(APPLE)
    set(_txt_verify_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_txt_verify_clt_bin}/ar" AND
       EXISTS "${_txt_verify_clt_bin}/ranlib" AND
       CMAKE_AR STREQUAL "/usr/bin/ar")
        set(CMAKE_AR "${_txt_verify_clt_bin}/ar" CACHE FILEPATH
            "Archiver for txt_verify" FORCE)
        set(CMAKE_RANLIB "${_txt_verify_clt_bin}/ranlib" CACHE FILEPATH
            "Ranlib for txt_verify" FORCE)
    endif()
endif()

add_library(txt_verify STATIC
    src/sha256.cpp
    src/txt_verify.cpp
)
target_include_directories(txt_verify PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(txt_verify PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_executable(txt_verify_tests tests/test_txt_verify.cpp)
target_link_libraries(txt_verify_tests PRIVATE txt_verify)
target_compile_options(txt_verify_tests PRIVATE -Wall -Wextra -Wpedantic)

add_test(NAME txt_verify_tests COMMAND txt_verify_tests)
