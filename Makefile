# Standalone build that does not require CMake.
# Usage: make        -> object library + test binary
#        make test   -> build and run the unit tests
#        make static -> additionally archive objects into a static library
#
# The default link uses the compiled objects directly, so no static archiver
# (ar/libtool) is required.  Override AR/RANLIB if your toolchain provides
# working ones, e.g. `make static AR=/path/to/llvm-ar`.

CXX ?= clang++
AR ?= ar
RANLIB ?= ranlib
CXXFLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude

BUILD_DIR := build_make
SRC := \
	src/sha1.cpp \
	src/base32hex.cpp \
	src/wire_name.cpp \
	src/nsec3.cpp \
	src/nsec3_hash.cpp \
	src/verify.cpp
OBJ := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(SRC))
LIB := $(BUILD_DIR)/libdnssec_nsec3.a
TEST_BIN := $(BUILD_DIR)/nsec3_tests

.PHONY: all static test clean

all: $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

static: $(LIB)

$(LIB): $(OBJ)
	$(AR) rcs $@ $(OBJ)
	-$(RANLIB) $@

$(TEST_BIN): tests/test_main.cpp $(OBJ)
	$(CXX) $(CXXFLAGS) $< $(OBJ) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
