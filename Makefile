# Zero-dependency build for the pcache writeback library and its tests.
CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wconversion -Werror -O2
CPPFLAGS += -Iinclude

BUILD_DIR := build
LIB := $(BUILD_DIR)/libpcache_writeback.a
TEST_BIN := $(BUILD_DIR)/pcache_tests

LIB_OBJ := $(BUILD_DIR)/writeback.o
TEST_OBJ := $(BUILD_DIR)/test_writeback.o

.PHONY: all test clean

all: $(LIB) $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: tests/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJ)
	ar rcs $@ $^

$(TEST_BIN): $(TEST_OBJ) $(LIB)
	$(CXX) $(CXXFLAGS) $^ -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
