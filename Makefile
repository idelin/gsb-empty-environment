# Standalone build for the LMP verification library and offline tests.
# Uses the exact warning bar from the task; zero external dependencies.
# Compiles every translation unit with the mandated flags and links the
# offline test binary directly against the library objects (no archive
# tooling required). The CMake build additionally produces liblmpverify.a.

CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -g
WARNFLAGS := -Wall -Wextra -Wconversion -Werror
CPPFLAGS := -Iinclude

BUILD_DIR := build-make
TEST_BIN := $(BUILD_DIR)/lmp_tests

LIB_SRCS := src/sha256.cpp src/wire.cpp src/auth.cpp \
            src/control_channel.cpp src/verify.cpp src/controller.cpp
LIB_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(LIB_SRCS))
TEST_OBJ := $(BUILD_DIR)/test_lmp.o

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(WARNFLAGS) $(CPPFLAGS) -c $< -o $@

$(TEST_OBJ): tests/test_lmp.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(WARNFLAGS) $(CPPFLAGS) -c $< -o $@

$(TEST_BIN): $(TEST_OBJ) $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) $(WARNFLAGS) $(CPPFLAGS) $^ -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
