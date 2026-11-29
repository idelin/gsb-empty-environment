CXX ?= clang++
CXXSTD := -std=c++17
WARN := -Wall -Wextra -Wconversion -Werror
INC := -Iinclude -Itests

TEST_SRCS := tests/main.cpp tests/test_pte_pkru.cpp tests/test_page_walk.cpp \
	tests/test_scanner.cpp tests/test_audit.cpp
BUILD_DIR := build
TEST_BIN := $(BUILD_DIR)/mpk_audit_tests

.PHONY: all test clean

all: test

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TEST_BIN): $(TEST_SRCS) | $(BUILD_DIR)
	$(CXX) $(CXXSTD) $(WARN) $(INC) $(TEST_SRCS) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
