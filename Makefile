# apkguard — direct strict C++17 build (no CMake required).
# Usage: make            # build tests + CLI
#        make test       # build and run the unit suite
#        make fixtures   # dump synthetic APK fixtures into ./fixtures

CXX ?= clang++
STRICT_FLAGS := -std=c++17 -Wall -Wextra -Wconversion -Werror
CPPFLAGS := $(STRICT_FLAGS) -Iinclude
BUILD := build-make

LIB_OBJS := $(BUILD)/zip.o $(BUILD)/signing.o $(BUILD)/audit.o
TEST_OBJ := $(BUILD)/test_apk_guard.o
CLI_OBJ := $(BUILD)/apk_audit_cli.o

.PHONY: all test fixtures clean

all: $(BUILD)/apkguard_tests $(BUILD)/apk-audit

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/zip.o: src/zip.cpp include/apkguard/*.hpp | $(BUILD)
	$(CXX) $(CPPFLAGS) -c $< -o $@

$(BUILD)/signing.o: src/signing.cpp include/apkguard/*.hpp | $(BUILD)
	$(CXX) $(CPPFLAGS) -c $< -o $@

$(BUILD)/audit.o: src/audit.cpp include/apkguard/*.hpp | $(BUILD)
	$(CXX) $(CPPFLAGS) -c $< -o $@

$(TEST_OBJ): tests/test_apk_guard.cpp tests/apk_builder.hpp include/apkguard/*.hpp | $(BUILD)
	$(CXX) $(CPPFLAGS) -Itests -c $< -o $@

$(CLI_OBJ): tools/apk_audit_cli.cpp include/apkguard/*.hpp | $(BUILD)
	$(CXX) $(CPPFLAGS) -c $< -o $@

$(BUILD)/apkguard_tests: $(TEST_OBJ) $(LIB_OBJS)
	$(CXX) $(TEST_OBJ) $(LIB_OBJS) -o $@

$(BUILD)/apk-audit: $(CLI_OBJ) $(LIB_OBJS)
	$(CXX) $(CLI_OBJ) $(LIB_OBJS) -o $@

test: $(BUILD)/apkguard_tests
	$(BUILD)/apkguard_tests

fixtures: $(BUILD)/apkguard_tests
	mkdir -p fixtures
	$(BUILD)/apkguard_tests --dump fixtures >/dev/null

clean:
	rm -rf $(BUILD) fixtures
