# CANsec library build + self-contained tests (macOS clang++ / GNU make).
CXX ?= clang++
CXXSTD ?= c++17
WARN ?= -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion
CPPFLAGS ?= -Iinclude
CXXFLAGS ?= -std=$(CXXSTD) -O2 $(WARN)
SANFLAGS ?= -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer

LIB_SRCS := src/cansec.cpp src/aes_gcm.cpp
TEST_SRC := tests/test_cansec.cpp
BUILD_DIR := build
TEST_BIN := $(BUILD_DIR)/test_cansec
SAN_BIN := $(BUILD_DIR)/test_cansec_san
DEMO_BIN := $(BUILD_DIR)/gateway_demo

.PHONY: all test san demo clean cmake-build

all: test

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TEST_BIN): $(TEST_SRC) $(LIB_SRCS) include/cansec/cansec.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $(TEST_SRC) $(LIB_SRCS) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

$(SAN_BIN): $(TEST_SRC) $(LIB_SRCS) include/cansec/cansec.hpp | $(BUILD_DIR)
	$(CXX) -std=$(CXXSTD) $(SANFLAGS) $(WARN) $(CPPFLAGS) $(TEST_SRC) $(LIB_SRCS) -o $@

san: $(SAN_BIN)
	./$(SAN_BIN)

$(DEMO_BIN): examples/gateway_demo.cpp $(LIB_SRCS) include/cansec/cansec.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) examples/gateway_demo.cpp $(LIB_SRCS) -o $@

demo: $(DEMO_BIN)
	./$(DEMO_BIN)

cmake-build:
	cmake -S . -B $(BUILD_DIR)/cmake -DCMAKE_BUILD_TYPE=Release
	cmake --build $(BUILD_DIR)/cmake --parallel
	ctest --test-dir $(BUILD_DIR)/cmake --output-on-failure

clean:
	rm -rf $(BUILD_DIR)
