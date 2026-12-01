# Builds libbtrfsguard (static library), the btrfs-approve CLI and the
# unit-test binary with the mandated strict C++17 warning flags.
#
#   make            build library + CLI + tests
#   make test       build and run the unit tests
#   make asan       build + run tests with AddressSanitizer/UBSan
#   make clean      remove build outputs

CXX ?= clang++

CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wconversion -Werror -Iinclude
TEST_CXXFLAGS := $(CXXFLAGS) -Isrc
ASAN_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer -g

BUILD := build
OBJ_DIR := $(BUILD)/obj

LIB_SRCS := \
	src/checksums.cpp \
	src/image_source.cpp \
	src/chunk_map.cpp \
	src/tree_walker.cpp \
	src/verifier.cpp \
	src/report.cpp \
	src/c_api.cpp
LIB_OBJS := $(patsubst %.cpp,$(OBJ_DIR)/%.o,$(LIB_SRCS))

CLI_SRC := tools/btrfs_approve.cpp
CLI_OBJ := $(OBJ_DIR)/tools/btrfs_approve.o

TEST_SRC := tests/test_btrfs_guard.cpp
TEST_OBJ := $(OBJ_DIR)/tests/test_btrfs_guard.o
FIXTURE_SRC := tools/btrfs_fixture.cpp
FIXTURE_OBJ := $(OBJ_DIR)/tools/btrfs_fixture.o
FIXTURE_CXXFLAGS := $(CXXFLAGS) -Isrc -Itests

LIB := $(BUILD)/libbtrfsguard.a
CLI := $(BUILD)/btrfs-approve
TEST_BIN := $(BUILD)/btrfsguard_tests
FIXTURE_BIN := $(BUILD)/btrfs-fixture

# Prefer the working Command Line Tools ar over the xcode-select shim.
CLT_AR := /Library/Developer/CommandLineTools/usr/bin/ar
ifeq ($(wildcard $(CLT_AR)),$(CLT_AR))
	AR := $(CLT_AR)
else
	AR ?= ar
endif

.PHONY: all test asan clean fixtures

all: $(LIB) $(CLI) $(TEST_BIN) $(FIXTURE_BIN)

$(OBJ_DIR)/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	@mkdir -p $(BUILD)
	$(AR) rcs $@ $^

$(CLI_OBJ): $(CLI_SRC)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(CLI): $(CLI_OBJ) $(LIB)
	$(CXX) $(CXXFLAGS) $< $(LIB) -o $@

$(TEST_OBJ): $(TEST_SRC)
	@mkdir -p $(@D)
	$(CXX) $(TEST_CXXFLAGS) -c $< -o $@

$(TEST_BIN): $(TEST_OBJ) $(LIB)
	$(CXX) $(TEST_CXXFLAGS) $< $(LIB) -o $@

$(FIXTURE_OBJ): $(FIXTURE_SRC) tests/btrfs_fixture.hpp
	@mkdir -p $(@D)
	$(CXX) $(FIXTURE_CXXFLAGS) -c $< -o $@

$(FIXTURE_BIN): $(FIXTURE_OBJ) $(LIB)
	$(CXX) $(FIXTURE_CXXFLAGS) $< $(LIB) -o $@

fixtures: $(FIXTURE_BIN)
	@mkdir -p $(BUILD)/fixtures
	$(FIXTURE_BIN) compliant-crc $(BUILD)/fixtures/compliant-crc.img
	$(FIXTURE_BIN) compliant-sha $(BUILD)/fixtures/compliant-sha.img
	$(FIXTURE_BIN) cycle $(BUILD)/fixtures/cycle.img
	$(FIXTURE_BIN) shared $(BUILD)/fixtures/shared.img
	$(FIXTURE_BIN) leaf-overlap $(BUILD)/fixtures/leaf-overlap.img
	$(FIXTURE_BIN) leaf-header $(BUILD)/fixtures/leaf-header.img
	$(FIXTURE_BIN) leaf-oob $(BUILD)/fixtures/leaf-oob.img
	$(FIXTURE_BIN) chunk-phys-oob $(BUILD)/fixtures/chunk-phys-oob.img
	$(FIXTURE_BIN) chunk-overflow $(BUILD)/fixtures/chunk-overflow.img
	$(FIXTURE_BIN) chunk-overlap $(BUILD)/fixtures/chunk-overlap.img

test: $(TEST_BIN)
	$(TEST_BIN)

asan:
	$(MAKE) clean
	$(MAKE) test CXXFLAGS="$(CXXFLAGS) $(ASAN_FLAGS)" TEST_CXXFLAGS="$(TEST_CXXFLAGS) $(ASAN_FLAGS)"
	@echo "Sanitizer run completed (ASan+UBSan); LSan is unavailable on macOS arm64."

clean:
	rm -rf $(BUILD)
