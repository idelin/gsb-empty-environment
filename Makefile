# Direct build without CMake (useful for quick verification / embedded hosts).
# Usage: make test   (builds and runs the full suite)

CXX ?= clang++
# GNU make ships a built-in default CXX=g++; prefer an available clang++
# unless the caller explicitly chose CXX (command line or environment).
ifeq ($(origin CXX),default)
  CXX := $(shell command -v clang++ 2>/dev/null || command -v g++ 2>/dev/null || echo c++)
endif
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude

LIB_SRCS := src/ccm_star.cpp src/frame_parser.cpp src/audit_engine.cpp
TEST_SRC := tests/test_zigbee_audit.cpp
HEADERS := include/zigbee_audit/zigbee_audit.hpp \
           include/zigbee_audit/soft_aes128.hpp \
           tests/frame_factory.hpp

BUILD_DIR := build-direct
TEST_BIN := $(BUILD_DIR)/zigbee_audit_tests

.PHONY: all test clean

all: $(TEST_BIN)

$(TEST_BIN): $(TEST_SRC) $(LIB_SRCS) $(HEADERS)
	mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(TEST_SRC) $(LIB_SRCS) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR) build
