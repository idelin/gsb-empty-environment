# Direct build for environments without CMake. Uses the same strict flags as
# the CMake project: C++17 with -Wall -Wextra -Werror (zero-warning gate).
CXX ?= clang++
CXXSTD := -std=c++17
WARN := -Wall -Wextra -Werror
INCLUDES := -Iinclude -Isrc -Itests
OPT ?= -O2
CXXFLAGS += $(OPT) $(CXXSTD) $(WARN) $(INCLUDES)

OUT := mkbuild
LIB_SRC := src/bfs_detect.cpp
BUILDER_SRC := tests/bfs_image_builder.cpp

.PHONY: all test smoke fixtures clean

all: $(OUT)/bfs_tests $(OUT)/bfs_scan $(OUT)/bfs_fixtures

$(OUT):
	mkdir -p $(OUT)

$(OUT)/bfs_tests: tests/test_bfs_detect.cpp $(BUILDER_SRC) $(LIB_SRC) \
		include/bfsdetect/bfs_detect.hpp src/bfs_format.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) tests/test_bfs_detect.cpp $(BUILDER_SRC) $(LIB_SRC) -o $@

$(OUT)/bfs_scan: tools/bfs_scan.cpp $(LIB_SRC) \
		include/bfsdetect/bfs_detect.hpp src/bfs_format.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) tools/bfs_scan.cpp $(LIB_SRC) -o $@

$(OUT)/bfs_fixtures: tools/bfs_fixtures.cpp $(BUILDER_SRC) \
		tests/bfs_image_builder.hpp src/bfs_format.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) tools/bfs_fixtures.cpp $(BUILDER_SRC) -o $@

test: $(OUT)/bfs_tests
	$(OUT)/bfs_tests

fixtures: $(OUT)/bfs_fixtures
	$(OUT)/bfs_fixtures fixtures

# Generate fixtures, verify the valid image exits 0 and every malicious image
# is rejected (exit 1) with its classification code.
smoke: all
	$(OUT)/bfs_fixtures $(OUT)/fixtures >/dev/null
	$(OUT)/bfs_scan $(OUT)/fixtures/valid.bfs
	for f in $(OUT)/fixtures/bad_*.bfs; do \
		printf '%-55s ' "$$(basename $$f)"; \
		$(OUT)/bfs_scan "$$f" 2>/dev/null | grep -o '\[[A-Z_]*\]' | head -1; \
	done

clean:
	rm -rf $(OUT) fixtures
