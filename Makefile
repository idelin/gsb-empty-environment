CXX ?= clang++
CXXSTD := -std=c++17
WARNINGS := -Wall -Wextra -Wconversion -Wpedantic -Werror
OPT := -O2
INCLUDES := -Iinclude

BUILD_DIR := build
LIB_SOURCES := src/sha256.cpp src/tpm2nv.cpp
LIB_OBJECTS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(LIB_SOURCES))
TEST_TARGET := $(BUILD_DIR)/test_tpm2nv

.PHONY: all test clean

all: $(TEST_TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXSTD) $(WARNINGS) $(OPT) $(INCLUDES) -c $< -o $@

$(TEST_TARGET): $(LIB_OBJECTS) tests/test_tpm2nv.cpp
	$(CXX) $(CXXSTD) $(WARNINGS) $(OPT) $(INCLUDES) \
		$(LIB_OBJECTS) tests/test_tpm2nv.cpp -o $@

test: $(TEST_TARGET)
	./$(TEST_TARGET)

clean:
	rm -rf $(BUILD_DIR)
