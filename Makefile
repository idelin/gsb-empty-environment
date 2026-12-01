# Direct build for environments without CMake. Uses the same strict contract
# as the CMake build: -std=c++17 -Wall -Wextra -Wconversion -Werror.
#
#   make            build static library, unit tests and CLI scanner
#   make test       build and run the unit test suite
#   make scan       build the CLI scanner
#   make clean      remove build outputs

CXX ?= clang++

STD_FLAGS := -std=c++17
WARN_FLAGS := -Wall -Wextra -Wconversion -Werror
OPT_FLAGS ?= -O2 -g

CXXFLAGS += $(STD_FLAGS) $(WARN_FLAGS) $(OPT_FLAGS)
CPPFLAGS += -Iinclude

BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/mk

LIB_SRCS := \
  src/raw_parser.cpp \
  src/interpreter.cpp \
  src/syscall_table.cpp \
  src/bpf_common.cpp \
  src/structural.cpp \
  src/symbolic.cpp \
  src/verifier.cpp
LIB_OBJS := $(patsubst src/%.cpp,$(OBJ_DIR)/%.o,$(LIB_SRCS))
LIB := $(BUILD_DIR)/libseccomp_verifier.a

TEST_SRC := tests/test_verifier.cpp
TEST_BIN := $(BUILD_DIR)/seccomp_tests

CLI_SRC := tools/seccomp_scan.cpp
CLI_BIN := $(BUILD_DIR)/seccomp_scan

.PHONY: all test scan clean

all: $(LIB) $(TEST_BIN) $(CLI_BIN)

$(OBJ_DIR)/%.o: src/%.cpp
	@mkdir -p $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(AR) rcs $@ $^

$(TEST_BIN): $(TEST_SRC) $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB_OBJS) -o $@

$(CLI_BIN): $(CLI_SRC) $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< $(LIB_OBJS) -o $@

test: $(TEST_BIN)
	$(TEST_BIN)

scan: $(CLI_BIN)
	$(CLI_BIN)

clean:
	rm -rf $(BUILD_DIR)
