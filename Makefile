CXX ?= clang++
AR ?= ar
CXXFLAGS := -std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion \
	-pedantic -Werror -Iinclude

BUILD_DIR := build
LIB := $(BUILD_DIR)/libebpf_verify.a
TEST_BIN := $(BUILD_DIR)/ebpf_verify_tests

LIB_SOURCES := $(wildcard src/*.cpp)
LIB_OBJECTS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(LIB_SOURCES))

TEST_SOURCES := $(wildcard tests/*.cpp)
TEST_OBJECTS := $(patsubst tests/%.cpp,$(BUILD_DIR)/tests_%.o,$(TEST_SOURCES))

.PHONY: all test clean

all: $(LIB)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/tests_%.o: tests/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJECTS)
	$(AR) rcs $@ $^

$(TEST_BIN): $(TEST_OBJECTS) $(LIB)
	$(CXX) $(CXXFLAGS) $(TEST_OBJECTS) $(LIB) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
