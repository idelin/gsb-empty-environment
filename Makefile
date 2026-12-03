# Minimal zero-dependency build for the afdx_guard C++17 library.
# Usage:
#   make            # build unit tests + demo + static archive
#   make test       # build and run the unit tests
#   make demo       # build and run the quickstart example
#   make clean      # remove build outputs

CXX ?= clang++
AR ?= ar
# On some macOS setups /usr/bin/ar is an xcode-select shim that fails without
# an active developer directory; prefer the real Command Line Tools archiver.
ifeq ($(AR),ar)
  ifneq ($(wildcard /Library/Developer/CommandLineTools/usr/bin/ar),)
    AR := /Library/Developer/CommandLineTools/usr/bin/ar
  endif
endif
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS ?= -Iinclude

BUILD := build-make
LIB_OBJ := $(BUILD)/afdx_guard.o
LIB := $(BUILD)/libafdx_guard.a
TEST_BIN := $(BUILD)/afdx_tests
DEMO_BIN := $(BUILD)/afdx_demo

.PHONY: all test demo clean

all: $(TEST_BIN) $(DEMO_BIN) $(LIB)

$(BUILD):
	mkdir -p $(BUILD)

$(LIB_OBJ): src/afdx_guard.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJ)
	$(AR) rcs $@ $<

$(TEST_BIN): tests/test_afdx_guard.cpp $(LIB_OBJ) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB_OBJ) -o $@

$(DEMO_BIN): examples/quickstart.cpp $(LIB_OBJ) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB_OBJ) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

demo: $(DEMO_BIN)
	$(DEMO_BIN)

clean:
	rm -rf $(BUILD)
