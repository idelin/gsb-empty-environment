# Zero-dependency build for embedded/host use. Override CXX as needed.
CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude -Isrc

SRCS := $(wildcard src/crypto/*.cpp) src/frame.cpp src/reassembly.cpp \
        src/session.cpp src/session_api.cpp src/stream_decoder.cpp
OBJS := $(SRCS:.cpp=.o)

all: sscp_tests

libsscp.a: $(OBJS)
	ar rcs $@ $^

sscp_tests: tests/test_sscp.cpp $(OBJS)
	$(CXX) $(CXXFLAGS) $< $(OBJS) -o $@

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

test: sscp_tests
	./sscp_tests

clean:
	rm -f $(OBJS) libsscp.a sscp_tests

.PHONY: all test clean
