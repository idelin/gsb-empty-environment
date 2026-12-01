# Standalone build for the mpgre library and its unit tests.
# The canonical strict flag set is:
#   -std=c++17 -Wall -Wextra -Wconversion -Werror
# For the CMake/CTest workflow use: make cmake   (or cmake -S . -B build && cmake --build build && ctest --test-dir build)

CXX ?= clang++

# On some macOS sandbox images /usr/bin/ar is an xcode-select shim without a
# configured developer directory; use the real Command Line Tools archiver
# when present. Else fall back to the PATH archiver (Linux/normal macOS).
CLT_AR := /Library/Developer/CommandLineTools/usr/bin/ar
ifneq ($(wildcard $(CLT_AR)),)
AR := $(CLT_AR)
else
AR ?= ar
endif

STRICT_FLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror
WARN_FLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror
INC := -Iinclude
BUILD := build-make

LIB := $(BUILD)/libmpgre.a
TEST_BIN := $(BUILD)/mpgre_tests
CHECK_BIN := $(BUILD)/mpgre_check

LIB_SRCS := src/error.cpp src/checksum.cpp src/prefix.cpp src/replay.cpp \
            src/authority.cpp src/verifier.cpp
TEST_SRCS := tests/main.cpp tests/test_gre.cpp tests/test_mpls.cpp \
             tests/test_inner.cpp tests/test_auth_replay.cpp

LIB_OBJS := $(patsubst src/%.cpp,$(BUILD)/lib/%.o,$(LIB_SRCS))
TEST_OBJS := $(patsubst tests/%.cpp,$(BUILD)/test/%.o,$(TEST_SRCS))

.PHONY: all lib test check cmake clean

all: $(TEST_BIN) $(CHECK_BIN)

$(BUILD)/lib/%.o: src/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(STRICT_FLAGS) $(INC) -c $< -o $@

$(BUILD)/test/%.o: tests/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(WARN_FLAGS) $(INC) -c $< -o $@

$(LIB): $(LIB_OBJS)
	@mkdir -p $(BUILD)
	$(AR) rcs $@ $^

$(TEST_BIN): $(TEST_OBJS) $(LIB)
	$(CXX) -std=c++17 $(TEST_OBJS) $(LIB) -o $@

$(CHECK_BIN): examples/mpgre_check.cpp $(LIB)
	$(CXX) $(WARN_FLAGS) $(INC) $< $(LIB) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

check: test

cmake:
	cmake -S . -B build-cmake
	cmake --build build-cmake -j
	ctest --test-dir build-cmake --output-on-failure

clean:
	rm -rf $(BUILD) build-cmake build
