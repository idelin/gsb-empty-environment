# Convenience build for environments without CMake. The canonical build is
# CMake (see CMakeLists.txt); this target mirrors it with clang++/g++.

CXX ?= clang++
CXXSTD := -std=c++17
WARN := -Wall -Wextra -Wpedantic -Wshadow
ROOT := $(CURDIR)
BUILD := $(ROOT)/build-make
FIX_DIR := $(ROOT)/tests/fixtures/generated

# Prefer the real Command Line Tools archiver over the /usr/bin xcode stub.
AR ?= ar
ifeq ($(shell test -x /Library/Developer/CommandLineTools/usr/bin/ar && echo yes),yes)
  AR := /Library/Developer/CommandLineTools/usr/bin/ar
endif

LIB_SRCS := src/koly.cpp src/mish.cpp src/audit.cpp src/report.cpp src/io.cpp
LIB_OBJS := $(patsubst src/%.cpp,$(BUILD)/%.o,$(LIB_SRCS))

TEST_SRCS := tests/test_main.cpp tests/test_koly.cpp tests/test_mish.cpp \
             tests/test_audit.cpp tests/test_fixture_files.cpp \
             tests/test_fuzz.cpp
TEST_OBJS := $(patsubst tests/%.cpp,$(BUILD)/test_%.o,$(TEST_SRCS))

COMMON_INCLUDES := -I$(ROOT)/include -I$(ROOT)/src -I$(ROOT)/tests
TEST_DEFS := -DDMG_GUARD_FIXTURE_DIR='"$(FIX_DIR)"'

.PHONY: all lib cli gen-fixtures test clean

all: lib cli gen-fixtures $(BUILD)/dmg_guard_tests

lib: $(BUILD)/libdmg_guard.a

cli: $(BUILD)/dmg_audit

gen-fixtures: $(BUILD)/dmg_guard_gen_fixtures
	$(BUILD)/dmg_guard_gen_fixtures $(FIX_DIR)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) -O2 $(COMMON_INCLUDES) -c $< -o $@

$(BUILD)/test_%.o: tests/%.cpp | $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) -O2 $(COMMON_INCLUDES) $(TEST_DEFS) -c $< -o $@

$(BUILD)/libdmg_guard.a: $(LIB_OBJS)
	$(AR) rcs $@ $^

$(BUILD)/dmg_audit: tools/dmg_audit.cpp $(BUILD)/libdmg_guard.a
	$(CXX) $(CXXSTD) $(WARN) -O2 $(COMMON_INCLUDES) $< \
		$(BUILD)/libdmg_guard.a -o $@

$(BUILD)/dmg_guard_gen_fixtures: tools/gen_fixtures.cpp | $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) -O2 -I$(ROOT)/include -I$(ROOT)/tests \
		$< -o $@

$(BUILD)/dmg_guard_tests: $(TEST_OBJS) $(BUILD)/libdmg_guard.a
	$(CXX) $(CXXSTD) $(WARN) -O2 $(TEST_OBJS) \
		$(BUILD)/libdmg_guard.a -o $@

test: gen-fixtures $(BUILD)/dmg_guard_tests
	$(BUILD)/dmg_guard_tests

clean:
	rm -rf $(BUILD) $(FIX_DIR)
