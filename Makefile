# Standalone build using the exact mandated strict flags. CMake/CTest is the
# primary build path; this Makefile is a zero-config alternative for embedding
# checks and quick iteration.

CXX ?= clang++
CXXFLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Itests

AR ?= ar
# macOS sandbox workaround: prefer the real CommandLineTools archiver when the
# /usr/bin/ar xcode-select shim is non-functional.
ifeq ($(wildcard /Library/Developer/CommandLineTools/usr/bin/ar),/Library/Developer/CommandLineTools/usr/bin/ar)
AR = /Library/Developer/CommandLineTools/usr/bin/ar
endif

BUILD_DIR := build-manual
FIXTURE_DIR := $(CURDIR)/$(BUILD_DIR)/luks2_fixtures

LIB_SRCS := src/sha256.cpp src/json.cpp src/luks2.cpp
LIB_OBJS := $(addprefix $(BUILD_DIR)/,$(notdir $(LIB_SRCS:.cpp=.o)))
LIB := $(BUILD_DIR)/libluks2guard.a
TEST_BIN := $(BUILD_DIR)/luks2_tests
CLI_BIN := $(BUILD_DIR)/luks2_verify

.PHONY: all test run-cli clean

all: $(TEST_BIN) $(CLI_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp include/luks2_guard/*.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	$(AR) rcs $@ $^

$(TEST_BIN): tests/luks2_tests.cpp tests/luks2_fixture.hpp $(LIB)
	$(CXX) $(CXXFLAGS) -DLUKS2_FIXTURE_DIR='"$(FIXTURE_DIR)"' \
		$< $(LIB) -o $@

$(CLI_BIN): tools/luks2_verify.cpp $(LIB)
	$(CXX) $(CXXFLAGS) $< $(LIB) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

run-cli: $(CLI_BIN) test
	$(CLI_BIN) $(FIXTURE_DIR)/compliant.luks2

clean:
	rm -rf $(BUILD_DIR) luks2_fixtures
