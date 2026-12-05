# Direct build with the system C++17 compiler (no CMake / third-party deps).
#   make test   # build and run the self-contained unit tests
#   make demo   # build and run the usage demo
#   make all    # build both binaries
#   make clean

CXX ?= clang++
CXXSTD ?= c++17
WARN_FLAGS ?= -Wall -Wextra -Wpedantic
INCLUDES := -Iinclude
SOURCES := src/sha256.cpp src/tesla.cpp
BUILD ?= build-make

TEST_BIN := $(BUILD)/tesla_tests
DEMO_BIN := $(BUILD)/tesla_demo

.PHONY: all test demo clean

all: $(TEST_BIN) $(DEMO_BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(TEST_BIN): $(SOURCES) tests/test_tesla.cpp include/tesla/sha256.hpp include/tesla/tesla.hpp | $(BUILD)
	$(CXX) -std=$(CXXSTD) -O2 $(WARN_FLAGS) $(INCLUDES) \
	    $(SOURCES) tests/test_tesla.cpp -o $@

$(DEMO_BIN): $(SOURCES) examples/demo.cpp include/tesla/sha256.hpp include/tesla/tesla.hpp | $(BUILD)
	$(CXX) -std=$(CXXSTD) -O2 $(WARN_FLAGS) $(INCLUDES) \
	    $(SOURCES) examples/demo.cpp -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

demo: $(DEMO_BIN)
	$(DEMO_BIN)

clean:
	rm -rf $(BUILD)
