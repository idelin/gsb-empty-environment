# Direct build fallback that does not require CMake.
#   make          -> build/gsb_tests
#   make test     -> build and run the full suite
#   make clean    -> remove build/

CXX ?= clang++
CXX_STANDARD ?= c++17
WARN_FLAGS ?= -Wall -Wextra -Wpedantic
INCLUDE_FLAGS := -Iinclude

CORE_SOURCES := $(wildcard src/*.cpp)
TEST_SOURCES := $(wildcard tests/test_*.cpp)
HEADERS := $(wildcard include/gsb/*.hpp) tests/test_framework.hpp tests/test_helpers.hpp

BIN_DIR := build
TEST_BIN := $(BIN_DIR)/gsb_tests

.PHONY: all test clean

all: $(TEST_BIN)

$(TEST_BIN): $(CORE_SOURCES) $(TEST_SOURCES) $(HEADERS) Makefile
	@mkdir -p $(BIN_DIR)
	$(CXX) -std=$(CXX_STANDARD) $(WARN_FLAGS) $(INCLUDE_FLAGS) \
		$(CORE_SOURCES) $(TEST_SOURCES) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BIN_DIR)
