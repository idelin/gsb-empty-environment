CXX ?= clang++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wconversion -Werror
INC := -Iinclude -Itests
BUILD := build/make
LIB_SOURCES := src/pe_guard_verify.cpp src/pe_guard_verify_engine.cpp
LIB_OBJECTS := $(patsubst src/%.cpp,$(BUILD)/%.o,$(LIB_SOURCES))

.PHONY: all test clean

all: $(BUILD)/libpe_guard_verify.a $(BUILD)/pe_guard_tests

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -Iinclude -c $< -o $@

$(BUILD)/libpe_guard_verify.a: $(LIB_OBJECTS)
	ar rcs $@ $^

# Direct object-link path: works in restricted toolchains that ship a
# compiler but no archiver, and produces the same test binary.
$(BUILD)/pe_guard_tests: tests/test_guard_verify.cpp $(LIB_OBJECTS)
	$(CXX) $(CXXFLAGS) $(INC) $^ -o $@

test: $(BUILD)/pe_guard_tests
	$(BUILD)/pe_guard_tests

clean:
	rm -rf $(BUILD)
