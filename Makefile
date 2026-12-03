# rdma_guard - zero-dependency C++17 RoCEv2 security verifier.
#
# Usage:
#   make            # build static library, unit tests and demo
#   make test       # build and run the unit test binary
#   make demo       # build and run the scripted attack demo
#   make clean

# Pick a working C++ compiler: honor an explicit make/command-line choice,
# otherwise prefer clang++ on PATH and fall back to g++.
ifeq ($(origin CXX),default)
  ifneq ($(shell command -v clang++ 2>/dev/null),)
    CXX := clang++
  else
    CXX := g++
  endif
endif

# The macOS /usr/bin/ar shim can fail when xcode-select has no active developer
# directory; use the real CommandLineTools archiver when present.
ifeq ($(origin AR),default)
  ifneq ($(wildcard /Library/Developer/CommandLineTools/usr/bin/ar),)
    AR := /Library/Developer/CommandLineTools/usr/bin/ar
  endif
endif

CXXSTD ?= c++17
WARN_FLAGS ?= -Wall -Wextra -Wpedantic
OPT_FLAGS ?= -O2

CXXFLAGS += -std=$(CXXSTD) $(OPT_FLAGS) $(WARN_FLAGS) -pthread -Iinclude

BUILD_DIR := build/make
OBJ_DIR := $(BUILD_DIR)/obj
LIB := $(BUILD_DIR)/librdma_guard.a
TEST_BIN := $(BUILD_DIR)/rdma_guard_tests
DEMO_BIN := $(BUILD_DIR)/rdma_guard_demo

LIB_SRCS := $(wildcard src/*.cpp)
LIB_OBJS := $(patsubst src/%.cpp,$(OBJ_DIR)/%.o,$(LIB_SRCS))
HEADERS := $(wildcard include/rdma_guard/*.hpp) tests/mini_test.hpp tests/frame_builder.hpp

TEST_SRCS := \
  tests/test_main.cpp \
  tests/test_wire.cpp \
  tests/test_psn_window.cpp \
  tests/test_registry.cpp \
  tests/test_verifier.cpp

.PHONY: all lib test run-tests demo run-demo clean

all: lib $(TEST_BIN) $(DEMO_BIN)

lib: $(LIB)

$(OBJ_DIR)/%.o: src/%.cpp $(HEADERS) | $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	$(AR) rcs $@ $^

$(TEST_BIN): $(TEST_SRCS) $(LIB) $(HEADERS)
	$(CXX) $(CXXFLAGS) -Itests $(TEST_SRCS) $(LIB) -o $@

$(DEMO_BIN): examples/demo.cpp $(LIB) $(HEADERS)
	$(CXX) $(CXXFLAGS) examples/demo.cpp $(LIB) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

run-tests: test

demo: $(DEMO_BIN)
	$(DEMO_BIN)

run-demo: demo

$(OBJ_DIR):
	mkdir -p $@

clean:
	rm -rf $(BUILD_DIR)
