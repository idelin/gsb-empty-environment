cmake_minimum_required(VERSION 3.16)
project(cheri_concentrate CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some CI/macOS sandboxes expose a Command Line Tools installation without a
# selected developer directory.  Prefer the direct CLT archiver there; the
# /usr/bin trampoline otherwise fails at archive time.
if(APPLE)
    execute_process(COMMAND xcode-select -p
                    RESULT_VARIABLE _cheri_xcode_result
                    OUTPUT_QUIET ERROR_QUIET)
    if(NOT _cheri_xcode_result EQUAL 0)
        set(_cheri_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
        if(EXISTS "${_cheri_clt_bin}/ar" AND EXISTS "${_cheri_clt_bin}/ranlib")
            set(CMAKE_AR "${_cheri_clt_bin}/ar" CACHE FILEPATH "" FORCE)
            set(CMAKE_RANLIB "${_cheri_clt_bin}/ranlib" CACHE FILEPATH "" FORCE)
        endif()
    endif()
    unset(_cheri_xcode_result)
    unset(_cheri_clt_bin)
endif()

add_library(cheri_concentrate STATIC src/concentrate.cpp)
target_include_directories(cheri_concentrate PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(cheri_concentrate PUBLIC cxx_std_17)

include(CTest)
if(BUILD_TESTING)
    add_executable(cheri_concentrate_tests tests/concentrate_tests.cpp)
    target_link_libraries(cheri_concentrate_tests PRIVATE cheri_concentrate)
    add_test(NAME cheri_concentrate_tests
             COMMAND cheri_concentrate_tests)
endif()
