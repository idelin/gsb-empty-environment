# Minimal zero-dependency build for ufs2_audit (C++17 standard library only).
# Usage:
#   make            build library, CLI and unit test binary
#   make test       build, run unit tests and CLI fixture checks
#   make fixtures   regenerate test images under build-make/fixtures
#   make clean      remove build outputs

CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow
CPPFLAGS += -Iinclude -Isrc
LDFLAGS ?=

BUILD_DIR := build-make
LIB := $(BUILD_DIR)/libufs2_audit.a
CLI := $(BUILD_DIR)/ufs2_audit_cli
TEST_BIN := $(BUILD_DIR)/ufs2_unit_tests
FIX_DIR := $(BUILD_DIR)/fixtures

LIB_SRCS := src/crc32c.cpp src/auditor.cpp
LIB_OBJS := $(LIB_SRCS:.cpp=.o)
LIB_OBJS := $(patsubst src/%,$(BUILD_DIR)/%,$(LIB_OBJS))

.PHONY: all test fixtures clean

all: $(CLI) $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR) $(FIX_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	ar rcs $@ $^

$(CLI): src/cli.cpp $(LIB) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB) $(LDFLAGS) -o $@

$(TEST_BIN): tests/test_main.cpp $(LIB) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Itests $< $(LIB) $(LDFLAGS) -o $@

fixtures: $(TEST_BIN)
	$(TEST_BIN) --gen-fixtures $(FIX_DIR)

test: all
	$(TEST_BIN)
	$(TEST_BIN) --gen-fixtures $(FIX_DIR) >/dev/null
	@echo "==> CLI end-to-end fixture checks"
	$(CLI) $(FIX_DIR)/legal_triple_indirect.img >/dev/null && \
		echo "  legal image admitted (exit 0)"
	@for f in crc_mismatch indirect_cycle cross_inode_conflict bitmap_ghost; do \
		if $(CLI) $(FIX_DIR)/$$f.img >/dev/null 2>&1; then \
			echo "  ERROR: $$f was accepted"; exit 1; \
		else \
			echo "  $$f rejected (non-zero exit)"; \
		fi; \
	done
	$(CLI) --help >/dev/null

clean:
	rm -rf $(BUILD_DIR)
