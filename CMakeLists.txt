cmake_minimum_required(VERSION 3.16)
project(nftguard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The stock /usr/bin/ar shim on some macOS command-line-tools installations
# delegates to xcode-select and fails in headless environments. Prefer the
# concrete toolchain archiver when it is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "ranlib" FORCE)
    endif()
endif()

add_library(nftguard STATIC
    src/tlv.cpp
    src/decode.cpp
    src/verify.cpp
)

target_include_directories(nftguard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_options(nftguard PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(nftguard PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -pedantic
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(nftguard_tests tests/test_nftguard.cpp)
    target_link_libraries(nftguard_tests PRIVATE nftguard)
    if(MSVC)
        target_compile_options(nftguard_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(nftguard_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
            -pedantic
        )
    endif()
    add_test(NAME nftguard_tests COMMAND nftguard_tests)
endif()

install(TARGETS nftguard
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
