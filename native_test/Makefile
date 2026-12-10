# C++ differential tests and the 10M-event benchmark harness.
CXX ?= clang++
OPT ?= -O3
STD ?= -std=c++17

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
ARCH ?= -arch arm64
DYLIB := ../hftbook/libhftbook.dylib
else
ARCH ?=
DYLIB := ../hftbook/libhftbook.so
endif

COMMON := $(OPT) $(STD) $(ARCH) -I..

.PHONY: all lib test full bench mapstress clean

all: diff_test bench_native map_stress

lib:
	$(MAKE) -C ../hftbook/native lib

diff_test: test_main.cpp gen.hpp ref_engine.hpp ../hftbook/native/hft_core.hpp
	$(CXX) $(COMMON) test_main.cpp -o diff_test

bench_native: bench_main.cpp gen.hpp ../hftbook/native/hft_core.hpp
	$(CXX) $(COMMON) bench_main.cpp -o bench_native

map_stress: map_stress.cpp ../hftbook/native/hft_core.hpp
	$(CXX) $(COMMON) map_stress.cpp -o map_stress

test: lib diff_test
	./diff_test $(DYLIB)

full: lib diff_test
	./diff_test $(DYLIB) full

bench: lib bench_native
	./bench_native $(DYLIB) 10000000 2000 2

clean:
	rm -f diff_test bench_native map_stress state_debug debug_test map_debug
