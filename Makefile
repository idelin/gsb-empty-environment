# Zero-config build for environments without CMake.
# Usage:
#   make            # build unit tests and demo
#   make test       # build and run the unit test suite
#   make demo       # build and run the end-to-end demo
#   make clean      # remove build outputs

CXX ?= clang++
CXXSTD := -std=c++17
WARN := -Wall -Wextra -Wpedantic
OPT ?= -O2
INCLUDES := -Iinclude
SOURCE_DIR_DEF := -DSECOC_SOURCE_DIR='"$(CURDIR)"'

BUILD_DIR := build-make
LIB_SRCS := src/config.cpp src/freshness.cpp src/frame_codec.cpp src/receiver.cpp
LIB_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(LIB_SRCS))

.PHONY: all test demo clean cmake-test

all: $(BUILD_DIR)/secoc_tests $(BUILD_DIR)/secoc_demo

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXSTD) $(WARN) $(OPT) $(INCLUDES) -c $< -o $@

$(BUILD_DIR)/secoc_tests: $(LIB_OBJS) tests/secoc_test.cpp
	$(CXX) $(CXXSTD) $(WARN) $(OPT) $(INCLUDES) $(SOURCE_DIR_DEF) \
		tests/secoc_test.cpp $(LIB_OBJS) -o $@

$(BUILD_DIR)/secoc_demo: $(LIB_OBJS) examples/secoc_demo.cpp
	$(CXX) $(CXXSTD) $(WARN) $(OPT) $(INCLUDES) $(SOURCE_DIR_DEF) \
		examples/secoc_demo.cpp $(LIB_OBJS) -o $@

test: $(BUILD_DIR)/secoc_tests
	./$(BUILD_DIR)/secoc_tests

demo: $(BUILD_DIR)/secoc_demo
	./$(BUILD_DIR)/secoc_demo config/secoc_example.conf

cmake-test:
	cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
	cmake --build build -j
	ctest --test-dir build --output-on-failure

clean:
	rm -rf $(BUILD_DIR) build
