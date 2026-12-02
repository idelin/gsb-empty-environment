# Fallback build for environments without CMake.  The canonical build is
# CMake (see CMakeLists.txt); this Makefile only needs a C++17 compiler.

CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2 -Iinclude

.PHONY: all test demo clean

all: test demo

test: build/sccp_tests
	./build/sccp_tests

demo: build/sccp_demo

build:
	mkdir -p build

build/sccp_tests: tests/test_sccp.cpp tests/interp.hpp include/sccp/sccp.hpp | build
	$(CXX) $(CXXFLAGS) -Itests tests/test_sccp.cpp -o $@

build/sccp_demo: examples/demo.cpp include/sccp/sccp.hpp | build
	$(CXX) $(CXXFLAGS) examples/demo.cpp -o $@

clean:
	rm -rf build
