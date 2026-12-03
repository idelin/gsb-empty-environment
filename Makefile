# Minimal embeddable build for the fdp_sim C++17 library.
# Usage: make            # build static library + tests + demo with strict flags
#        make test       # build and run the conformance test suite
#        make demo       # build and run the WAF comparison demo
#        make clean

CXX ?= g++
CXXSTD := -std=c++17
WARN_FLAGS := -Wall -Wextra -Wconversion -Werror -Wpedantic
OPT ?= -O2
INCLUDE_FLAGS := -Iinclude
CXXFLAGS := $(CXXSTD) $(OPT) $(WARN_FLAGS) $(INCLUDE_FLAGS)

OUT := out
LIB_OBJ := $(OUT)/fdp.cpp.o
LIB := $(OUT)/libfdp_sim.a
TEST_BIN := $(OUT)/fdp_tests
DEMO_BIN := $(OUT)/fdp_demo

.PHONY: all test demo clean

all: $(LIB) $(TEST_BIN) $(DEMO_BIN)

$(OUT):
	mkdir -p $(OUT)

$(LIB_OBJ): src/fdp.cpp | $(OUT)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJ)
	ar rcs $@ $<

$(TEST_BIN): tests/test_fdp.cpp $(LIB)
	$(CXX) $(CXXFLAGS) $< $(LIB) -o $@

$(DEMO_BIN): examples/waf_compare.cpp $(LIB)
	$(CXX) $(CXXFLAGS) $< $(LIB) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

demo: $(DEMO_BIN)
	$(DEMO_BIN)

clean:
	rm -rf $(OUT)
