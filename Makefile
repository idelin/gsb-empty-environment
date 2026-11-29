CXX ?= c++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wconversion -Werror
BUILD_DIR ?= build
TEST_BIN := $(BUILD_DIR)/acpivfy_tests

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $@

$(TEST_BIN): tests/test_verifier.cpp tests/table_builder.hpp \
		$(wildcard include/acpivfy/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -Iinclude -Itests tests/test_verifier.cpp -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
