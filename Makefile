CXX ?= g++
CXXFLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -O2

BUILD_DIR := build
TEST_BIN := $(BUILD_DIR)/test_buddy

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TEST_BIN): tests/test_buddy.cpp include/buddy_allocator.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_buddy.cpp -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
