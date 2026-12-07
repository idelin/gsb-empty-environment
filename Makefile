# 极简无第三方依赖构建入口（也可使用 CMake：见 README.md）。
#   make test   构建并运行单元测试
#   make demo   构建并运行接入示例
#   make all    两者都构建
#   make clean

CXX ?= clang++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Iinclude
BUILD_DIR ?= build-make

.PHONY: all test demo run-test run-demo clean

all: $(BUILD_DIR)/devapc_tests $(BUILD_DIR)/devapc_demo

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/devapc_tests: tests/test_devapc.cpp src/devapc.cpp include/devapc/devapc.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_devapc.cpp src/devapc.cpp -o $@

$(BUILD_DIR)/devapc_demo: examples/demo.cpp src/devapc.cpp include/devapc/devapc.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) examples/demo.cpp src/devapc.cpp -o $@

test: $(BUILD_DIR)/devapc_tests
	$(BUILD_DIR)/devapc_tests

demo: $(BUILD_DIR)/devapc_demo
	$(BUILD_DIR)/devapc_demo

run-test: test

run-demo: demo

clean:
	rm -rf $(BUILD_DIR)
