cmake_minimum_required(VERSION 3.16)
project(ntfs_forensics LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ntfs_forensics STATIC
    src/ntfs_forensics.cpp
)
add_library(ntfs_forensics::ntfs_forensics ALIAS ntfs_forensics)

target_include_directories(ntfs_forensics
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

include(GNUInstallDirs)
install(TARGETS ntfs_forensics
    EXPORT ntfs_forensicsTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT ntfs_forensicsTargets
    FILE ntfs_forensicsTargets.cmake
    NAMESPACE ntfs_forensics::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ntfs_forensics
)

if(MSVC)
    target_compile_options(ntfs_forensics PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(ntfs_forensics PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(ntfs_forensics_tests
        tests/ntfs_forensics_tests.cpp
    )
    target_link_libraries(ntfs_forensics_tests PRIVATE ntfs_forensics)
    if(MSVC)
        target_compile_options(ntfs_forensics_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(ntfs_forensics_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()
    add_test(NAME ntfs_forensics_tests COMMAND ntfs_forensics_tests)
endif()
