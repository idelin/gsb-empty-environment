cmake_minimum_required(VERSION 3.16)
project(w29_1587f22d1a CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(smmuv3_verifier STATIC
    src/descriptors.cpp
    src/memory.cpp
    src/verifier.cpp
)
add_library(smmuv3::verifier ALIAS smmuv3_verifier)
target_include_directories(smmuv3_verifier PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(smmuv3_verifier PUBLIC cxx_std_17)
set_target_properties(smmuv3_verifier PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(smmuv3_verifier PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

enable_testing()
add_executable(smmuv3_verifier_tests tests/test_verifier.cpp)
target_link_libraries(smmuv3_verifier_tests PRIVATE smmuv3_verifier)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(smmuv3_verifier_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()
add_test(NAME smmuv3_verifier_tests COMMAND smmuv3_verifier_tests)

include(GNUInstallDirs)
install(TARGETS smmuv3_verifier
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
