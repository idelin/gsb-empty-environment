# Convenience build for rpmscan (CMake is the primary build; this Makefile
# provides a zero-config path on macOS with clang++).
#
#   make            build library objects, CLI, unit tests and generator
#   make test       build and run the C++ unit tests + CLI fixture checks
#   make fixtures   (re)generate tests/fixtures/*.rpm
#   make clean      remove build-make/

CLANGXX := $(shell command -v clang++ 2>/dev/null)
ifeq ($(origin CXX),default)
  ifneq ($(CLANGXX),)
    CXX := clang++
  endif
endif
CXX ?= clang++

CLT_BIN := /Library/Developer/CommandLineTools/usr/bin
ifeq ($(origin AR),default)
  ifneq ($(wildcard $(CLT_BIN)/ar),)
    AR := $(CLT_BIN)/ar
  endif
endif
AR ?= ar

STD := -std=c++17
WARN := -Wall -Wextra -Wpedantic
OPT ?= -O2 -g
CXXFLAGS ?= $(STD) $(WARN) $(OPT)
CPPFLAGS += -Iinclude -Itests -DRPMTEST_FIXTURES_DIR='"$(CURDIR)/tests/fixtures"'
LDLIBS ?=

BUILD := build-make
LIB := $(BUILD)/librpmscan.a
CLI := $(BUILD)/rpmscan_cli
TEST := $(BUILD)/rpmscan_tests
GEN := $(BUILD)/rpmscan_gen_fixtures
FIX_DIR := tests/fixtures

LIB_SRCS := src/sha256.cpp src/rpm_scanner.cpp
LIB_OBJS := $(patsubst src/%.cpp,$(BUILD)/src/%.o,$(LIB_SRCS))
AR ?= ar

.PHONY: all test fixtures cli clean check-cli

all: $(LIB) $(CLI) $(TEST) $(GEN)

$(BUILD):
	mkdir -p $(BUILD)/src $(BUILD)/tools $(BUILD)/tests

$(BUILD)/src/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	$(AR) rcs $@ $^

$(CLI): tools/rpmscan_cli.cpp $(LIB) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB) -o $@ $(LDLIBS)

$(TEST): tests/test_rpmscan.cpp tests/rpm_builder.hpp $(LIB) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB) -o $@ $(LDLIBS)

$(GEN): tools/gen_fixtures.cpp tests/rpm_builder.hpp $(LIB) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB) -o $@ $(LDLIBS)

fixtures: $(GEN)
	mkdir -p $(FIX_DIR)
	$(GEN) $(FIX_DIR)

check-cli: $(CLI) fixtures
	/bin/sh tests/run_cli_checks.sh $(CLI) $(FIX_DIR) $(GEN)

test: $(TEST)
	$(TEST)
	$(MAKE) check-cli

cli: $(CLI)

clean:
	rm -rf $(BUILD)
