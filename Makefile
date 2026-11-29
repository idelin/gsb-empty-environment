# Direct, zero-CMake build for the SPC-4 persistent reservation library.

CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion \
            -Wpedantic -Wshadow -Werror -O2 -Iinclude

BUILD_DIR := build
LIB := $(BUILD_DIR)/libscsi_pr.a
TEST_BIN := $(BUILD_DIR)/test_pr

.PHONY: all test clean

all: $(LIB) $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/pr.o: src/pr.cpp include/scsi/pr.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c src/pr.cpp -o $@

$(BUILD_DIR)/test_pr.o: tests/test_pr.cpp include/scsi/pr.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c tests/test_pr.cpp -o $@

$(LIB): $(BUILD_DIR)/pr.o
	ar rcs $@ $^

$(TEST_BIN): $(BUILD_DIR)/test_pr.o $(LIB)
	$(CXX) $(CXXFLAGS) $(BUILD_DIR)/test_pr.o $(LIB) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
