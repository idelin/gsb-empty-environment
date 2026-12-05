# Convenience build for the Wireless M-Bus secure engine.
# Uses only the C++17 standard library and the local sources; no CMake or
# external dependencies are required. For the CMake/CTest workflow see README.

CXX ?= clang++
CXX_STANDARD ?= c++17
WARNINGS ?= -Wall -Wextra
OPTIMIZE ?= -O2
CXXFLAGS ?= -std=$(CXX_STANDARD) $(WARNINGS) $(OPTIMIZE) -Iinclude

BUILD_DIR := build/bin
LIB_SRCS := $(wildcard src/*.cpp)
HEADERS := $(wildcard include/wmbus/*.hpp)
TEST_BIN := $(BUILD_DIR)/wmbus_tests
DEMO_BIN := $(BUILD_DIR)/wmbus_demo

.PHONY: all test demo clean

all: $(TEST_BIN) $(DEMO_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TEST_BIN): tests/test_wmbus.cpp $(LIB_SRCS) $(HEADERS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_wmbus.cpp $(LIB_SRCS) -o $@

$(DEMO_BIN): examples/wmbus_demo.cpp $(LIB_SRCS) $(HEADERS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) examples/wmbus_demo.cpp $(LIB_SRCS) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

demo: $(DEMO_BIN)
	$(DEMO_BIN) --selftest

clean:
	rm -rf $(BUILD_DIR)
