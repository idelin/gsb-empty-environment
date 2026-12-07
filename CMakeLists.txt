cmake_minimum_required(VERSION 3.16)

if(APPLE)
    foreach(ecoff_toolchain_root
        "/Library/Developer/CommandLineTools"
        "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain"
    )
        if(EXISTS "${ecoff_toolchain_root}/usr/bin/ar")
            set(CMAKE_AR "${ecoff_toolchain_root}/usr/bin/ar" CACHE FILEPATH
                "Archiver used by ECOFF scanner build" FORCE)
            if(EXISTS "${ecoff_toolchain_root}/usr/bin/ranlib")
                set(CMAKE_RANLIB "${ecoff_toolchain_root}/usr/bin/ranlib" CACHE FILEPATH
                    "Ranlib used by ECOFF scanner build" FORCE)
            endif()
            break()
        endif()
    endforeach()
endif()

project(w07_0a2e44de16 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ecoff_scan STATIC
    src/ecoff_scanner.cpp
)
target_include_directories(ecoff_scan PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(ecoff_scan PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
)

add_executable(ecoff-scan src/main.cpp)
target_link_libraries(ecoff-scan PRIVATE ecoff_scan)
target_compile_options(ecoff-scan PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
)

enable_testing()
add_executable(test_ecoff_scanner tests/test_ecoff_scanner.cpp)
target_link_libraries(test_ecoff_scanner PRIVATE ecoff_scan)
target_compile_options(test_ecoff_scanner PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
)
add_test(NAME ecoff_scanner_tests COMMAND test_ecoff_scanner)

option(ECOFF_BUILD_FUZZ "Build the libFuzzer target when the compiler provides it" OFF)
if(ECOFF_BUILD_FUZZ)
    add_executable(ecoff-fuzz tests/fuzz_ecoff.cpp)
    target_link_libraries(ecoff-fuzz PRIVATE ecoff_scan)
    target_compile_options(ecoff-fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(ecoff-fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
endif()

include(GNUInstallDirs)
install(TARGETS ecoff_scan
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ecoff_scan
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(TARGETS ecoff-scan
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
