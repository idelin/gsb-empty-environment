CXX ?= clang++
AR := /Library/Developer/CommandLineTools/usr/bin/ar

CXXFLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -O2

BUILD_DIR := build
LIB := $(BUILD_DIR)/libamdvi_verify.a
TEST_BIN := $(BUILD_DIR)/amdvi_tests

LIB_SRCS := src/amdvi_verifier.cpp src/amdvi_engine.cpp
LIB_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(LIB_SRCS))

.PHONY: all clean test

all: $(LIB)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	$(AR) rcs $@ $(LIB_OBJS)

$(TEST_BIN): tests/test_amdvi.cpp $(LIB)
	$(CXX) $(CXXFLAGS) -Itests tests/test_amdvi.cpp $(LIB_OBJS) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
