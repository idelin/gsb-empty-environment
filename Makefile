CXX ?= clang++
AR ?= ar
CXXFLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic \
            -Wshadow -Wsign-conversion -Iinclude

BUILD_DIR := build
LIB := $(BUILD_DIR)/libpku_audit.a
TEST_BIN := $(BUILD_DIR)/pku_audit_tests
EXAMPLE_BIN := $(BUILD_DIR)/audit_example

.PHONY: all test example clean

all: $(LIB) $(TEST_BIN) $(EXAMPLE_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/pku_audit.o: src/pku_audit.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/test_pku_audit.o: tests/test_pku_audit.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/link_check_tu.o: tests/link_check_tu.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(BUILD_DIR)/pku_audit.o
	$(AR) rcs $@ $^

$(TEST_BIN): $(BUILD_DIR)/test_pku_audit.o \
             $(BUILD_DIR)/link_check_tu.o $(LIB)
	$(CXX) $(CXXFLAGS) \
	    $(BUILD_DIR)/test_pku_audit.o \
	    $(BUILD_DIR)/link_check_tu.o \
	    $(LIB) -o $@

$(BUILD_DIR)/audit_example.o: examples/audit_example.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(EXAMPLE_BIN): $(BUILD_DIR)/audit_example.o $(LIB)
	$(CXX) $(CXXFLAGS) $(BUILD_DIR)/audit_example.o $(LIB) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
