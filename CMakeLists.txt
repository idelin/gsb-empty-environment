cmake_minimum_required(VERSION 3.16)
project(nft_preflight VERSION 1.0.0 LANGUAGES CXX)

if(APPLE)
    set(_nftv_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_nftv_clt_bin}/ar" AND
       (NOT DEFINED CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
        set(CMAKE_AR "${_nftv_clt_bin}/ar" CACHE FILEPATH "" FORCE)
    endif()
    if(EXISTS "${_nftv_clt_bin}/ranlib" AND
       (NOT DEFINED CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
        set(CMAKE_RANLIB "${_nftv_clt_bin}/ranlib" CACHE FILEPATH "" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nft_preflight src/validator.cpp)
add_library(nft_preflight::nft_preflight ALIAS nft_preflight)

target_include_directories(nft_preflight
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_options(nft_preflight PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

include(CTest)
if(BUILD_TESTING)
    add_executable(nft_preflight_tests tests/test_validator.cpp)
    target_link_libraries(nft_preflight_tests PRIVATE nft_preflight)
    target_compile_options(nft_preflight_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
    add_test(NAME nft_preflight_tests COMMAND nft_preflight_tests)
endif()

install(TARGETS nft_preflight
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
