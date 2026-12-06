# 便捷构建入口 (无 CMake 也可直接用 clang++/g++ 构建静态库与测试)。
# 用法:
#   make            构建静态库与测试
#   make test       构建并运行单元测试
#   make lib        仅构建 libhawk_auth.a
#   make clean      清理构建产物

CXX ?= clang++
CXXSTD ?= -std=c++17
CXXFLAGS ?= $(CXXSTD) -O2 -Wall -Wextra -Wpedantic -Iinclude

# macOS 精简环境下 /usr/bin/ar 可能是失效的 xcode-select 垫片;
# 若默认 ar 解析到 /usr/bin/ar 且 CommandLineTools 提供真实 ar, 则回退。
AR_BIN := $(shell command -v ar 2>/dev/null)
CLT_AR := /Library/Developer/CommandLineTools/usr/bin/ar
ifeq ($(AR_BIN),/usr/bin/ar)
  ifneq ($(wildcard $(CLT_AR)),)
    AR := $(CLT_AR)
  else
    AR ?= ar
  endif
else
  AR ?= ar
endif

BUILD_DIR := build
LIB := $(BUILD_DIR)/libhawk_auth.a
TEST_BIN := $(BUILD_DIR)/hawk_tests
LIB_OBJ := $(BUILD_DIR)/hawk_auth.o

.PHONY: all lib test clean

all: $(TEST_BIN)

lib: $(LIB)

test: $(TEST_BIN)
	./$(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(LIB_OBJ): src/hawk_auth.cpp include/hawk/hawk_auth.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c src/hawk_auth.cpp -o $(LIB_OBJ)

$(LIB): $(LIB_OBJ)
	$(AR) rcs $(LIB) $(LIB_OBJ)

$(TEST_BIN): tests/test_hawk_auth.cpp $(LIB) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_hawk_auth.cpp $(LIB) -o $(TEST_BIN)

clean:
	rm -rf $(BUILD_DIR)
