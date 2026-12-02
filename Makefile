CXX ?= clang++
AR ?= ar

ifeq ($(AR),ar)
  ifneq ($(wildcard /Library/Developer/CommandLineTools/usr/bin/ar),)
    AR := /Library/Developer/CommandLineTools/usr/bin/ar
  endif
endif

BUILD_DIR ?= build
INCLUDE_DIR := include

WARN_FLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror
CXXFLAGS ?= $(WARN_FLAGS)
CPPFLAGS ?= -I$(INCLUDE_DIR)

LIB_OBJ := $(BUILD_DIR)/pfcp_verify.o
LIB := $(BUILD_DIR)/libpfcp_verify.a
TEST_BIN := $(BUILD_DIR)/pfcp_tests

PUBLIC_HEADER := $(INCLUDE_DIR)/pfcp_verify/pfcp_verify.hpp

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(LIB_OBJ): src/pfcp_verify.cpp $(PUBLIC_HEADER) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c src/pfcp_verify.cpp -o $(LIB_OBJ)

$(LIB): $(LIB_OBJ)
	$(AR) rcs $(LIB) $(LIB_OBJ)

$(TEST_BIN): tests/test_pfcp.cpp $(LIB) $(PUBLIC_HEADER)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_pfcp.cpp $(LIB) -o $(TEST_BIN)

test: $(TEST_BIN)
	$(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
