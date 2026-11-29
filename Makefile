# Fallback build that needs only clang++ (no platform archiver shim).
CXX ?= clang++
CXXSTD := -std=c++17
WARN := -Wall -Wextra -Wconversion -Wsign-conversion -Werror
INC := -Iinclude -Itests
BUILD := build

LIB_SRCS := src/apei_audit.cpp
LIB_OBJS := $(BUILD)/apei_audit.o
TEST_BIN := $(BUILD)/apei_audit_tests

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(INC) -c $< -o $@

# A relocatable object works as a fully functional static archive input for
# the linker and avoids depending on a working ar/ranlib toolchain shim.
$(BUILD)/libapei_audit.a: $(LIB_OBJS)
	cp $(LIB_OBJS) $(BUILD)/libapei_audit.a

$(TEST_BIN): tests/test_apei_audit.cpp $(BUILD)/libapei_audit.a
	$(CXX) $(CXXSTD) $(WARN) $(INC) tests/test_apei_audit.cpp \
		$(BUILD)/libapei_audit.a -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD)
