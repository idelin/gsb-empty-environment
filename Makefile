# 直接编译入口 (不依赖 CMake)：make && ./send_tests
CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude -Itests

LIB_SRCS := src/send.cpp
TEST_SRCS := tests/test_send.cpp

send_tests: $(LIB_SRCS) $(TEST_SRCS) include/send/send.hpp tests/sha1.hpp
	$(CXX) $(CXXFLAGS) $(LIB_SRCS) $(TEST_SRCS) -o $@

lib: $(LIB_SRCS) include/send/send.hpp
	$(CXX) $(CXXFLAGS) -c $(LIB_SRCS) -o send.o

test: send_tests
	./send_tests

clean:
	rm -f send_tests send.o

.PHONY: test clean lib
