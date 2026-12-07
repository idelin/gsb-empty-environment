# Minimal out-of-tree-free build for the VDI audit component.
# Primary build is CMake (see CMakeLists.txt); this Makefile is a convenience
# for service images that only have make + a C++17 compiler.

ifeq ($(origin CXX),default)
CXX = c++
endif

STD   = -std=c++17
WARN  = -Wall -Wextra -Wpedantic
OPT   ?= -O2
INC   = -Iinclude -Itests
BUILD ?= build-make

LIB_SRC     = src/vdi_audit.cpp
LIB_HEADER = include/vdi_audit/vdi_audit.hpp
FIXTURE     = tests/vdi_fixture.hpp

.PHONY: all test clean samples

all: $(BUILD)/vdi-audit $(BUILD)/test_vdi_audit $(BUILD)/vdi-sample-gen

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/vdi-audit: $(LIB_SRC) src/vdi_audit_cli.cpp $(LIB_HEADER) | $(BUILD)
	$(CXX) $(STD) $(OPT) $(WARN) -Iinclude $(LIB_SRC) src/vdi_audit_cli.cpp \
		-o $@

$(BUILD)/test_vdi_audit: $(LIB_SRC) tests/test_vdi_audit.cpp $(FIXTURE) \
		$(LIB_HEADER) | $(BUILD)
	$(CXX) $(STD) $(OPT) $(WARN) $(INC) $(LIB_SRC) tests/test_vdi_audit.cpp \
		-o $@

$(BUILD)/vdi-sample-gen: $(LIB_SRC) tests/gen_samples.cpp $(FIXTURE) \
		$(LIB_HEADER) | $(BUILD)
	$(CXX) $(STD) $(OPT) $(WARN) $(INC) $(LIB_SRC) tests/gen_samples.cpp \
		-o $@

test: $(BUILD)/test_vdi_audit
	$(BUILD)/test_vdi_audit

samples: $(BUILD)/vdi-sample-gen
	$(BUILD)/vdi-sample-gen $(BUILD)/samples

clean:
	rm -rf $(BUILD)
