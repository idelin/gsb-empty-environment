cmake_minimum_required(VERSION 3.16)

project(mikey_psk_verifier VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar"
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib"
   AND (NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "CLT archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "CLT ranlib" FORCE)
    set(CMAKE_CXX_ARCHIVE_CREATE
        "${CMAKE_AR} qc <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_FINISH "${CMAKE_RANLIB} <TARGET>")
endif()

add_library(mikey_psk STATIC
    src/crypto.cpp
    src/mikey.cpp
)
add_library(mikey::psk ALIAS mikey_psk)

target_include_directories(mikey_psk
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(mikey_psk PUBLIC cxx_std_17)

include(GNUInstallDirs)
install(TARGETS mikey_psk
    EXPORT mikey_psk_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT mikey_psk_targets
    NAMESPACE mikey::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mikey_psk
)

include(CTest)
if(BUILD_TESTING)
    add_executable(mikey_psk_tests tests/test_mikey.cpp)
    target_link_libraries(mikey_psk_tests PRIVATE mikey_psk)
    add_test(NAME mikey_psk_tests COMMAND mikey_psk_tests)
endif()
