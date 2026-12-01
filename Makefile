# nvme_guard — pure C++17 NVMe SQE verification component.
#
#   make          build the unit-test binary with the mandated flags
#   make test     build and run the 17-case unit suite
#   make clean    remove the generated test binary

CXX      ?= clang++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude

TEST_BIN := nvme_guard_tests
LIB_SRC  := src/nvme_guard.cpp
TEST_SRC := tests/test_nvme_guard.cpp
HEADER   := include/nvme_guard/nvme_guard.hpp

.PHONY: all test clean

all: $(TEST_BIN)

$(TEST_BIN): $(LIB_SRC) $(TEST_SRC) $(HEADER)
	$(CXX) $(CXXFLAGS) $(LIB_SRC) $(TEST_SRC) -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -f $(TEST_BIN)
