# Zero-dependency build for the CAKE core and its deterministic tests.
CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wconversion -Werror
INCLUDES := -Iinclude

BUILD_DIR := build
TEST_BIN := $(BUILD_DIR)/cake_tests

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TEST_BIN): tests/cake_tests.cpp $(wildcard include/cake/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
