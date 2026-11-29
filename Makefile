# Zero-dependency, warning-clean build.
CXX ?= g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wconversion -Werror -pthread
INC := -Iinclude -Itests
BUILD := build

TEST_SRCS := tests/test_main.cpp tests/test_capture.cpp \
             tests/test_executor.cpp tests/test_update.cpp \
             tests/test_property.cpp

.PHONY: all test demo clean

all: test demo

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/cgl_tests: $(TEST_SRCS) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(INC) $(TEST_SRCS) -o $@

$(BUILD)/demo: examples/demo.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -Iinclude $< -o $@

test: $(BUILD)/cgl_tests
	./$(BUILD)/cgl_tests

demo: $(BUILD)/demo
	./$(BUILD)/demo

clean:
	rm -rf $(BUILD)
