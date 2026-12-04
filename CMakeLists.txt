cmake_minimum_required(VERSION 3.16)
project(w05_1022bf668e CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(vboot_verified_boot
	src/verified_boot.cpp
	src/crypto.cpp
)
target_include_directories(vboot_verified_boot
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/include
	PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_features(vboot_verified_boot PUBLIC cxx_std_17)
if(MSVC)
	target_compile_options(vboot_verified_boot PRIVATE /W4)
else()
	target_compile_options(vboot_verified_boot PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
	add_executable(vboot_verified_boot_tests
		tests/verified_boot_tests.cpp
	)
	target_link_libraries(vboot_verified_boot_tests PRIVATE vboot_verified_boot)
	if(MSVC)
		target_compile_options(vboot_verified_boot_tests PRIVATE /W4)
	else()
		target_compile_options(vboot_verified_boot_tests PRIVATE -Wall -Wextra -Wpedantic)
	endif()
	add_test(NAME vboot_verified_boot_tests COMMAND vboot_verified_boot_tests)
endif()
