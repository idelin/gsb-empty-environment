cmake_minimum_required(VERSION 3.16)

project(apparmor_policy_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On macOS, /usr/bin/ar may be an xcrun shim that fails when the active
# developer directory is not configured. Prefer a concrete CommandLineTools
# archiver when one is available; Linux toolchains are left untouched.
if(APPLE)
    find_program(AAUDIT_AR_TOOL
        NAMES llvm-ar ar
        HINTS /Library/Developer/CommandLineTools/usr/bin
    )
    find_program(AAUDIT_RANLIB_TOOL
        NAMES llvm-ranlib ranlib
        HINTS /Library/Developer/CommandLineTools/usr/bin
    )
    if(AAUDIT_AR_TOOL)
        set(CMAKE_AR "${AAUDIT_AR_TOOL}" CACHE FILEPATH "Static archiver" FORCE)
    endif()
    if(AAUDIT_RANLIB_TOOL)
        set(CMAKE_RANLIB "${AAUDIT_RANLIB_TOOL}" CACHE FILEPATH "Static archiver indexer" FORCE)
    endif()
endif()

add_library(aaudit STATIC
    src/unpack.cpp
    src/hfa.cpp
    src/path_audit.cpp
)
add_library(aaudit::aaudit ALIAS aaudit)

target_include_directories(aaudit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(aaudit PUBLIC cxx_std_17)
target_compile_options(aaudit PRIVATE -Wall -Wextra -Wconversion -Werror)
set_target_properties(aaudit PROPERTIES POSITION_INDEPENDENT_CODE ON)

install(TARGETS aaudit ARCHIVE DESTINATION lib)
install(DIRECTORY include/ DESTINATION include)

include(CTest)
if(BUILD_TESTING)
    add_executable(aaudit_tests tests/test_main.cpp)
    target_link_libraries(aaudit_tests PRIVATE aaudit)
    target_compile_options(aaudit_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
    add_test(NAME aaudit_tests COMMAND aaudit_tests)
endif()
