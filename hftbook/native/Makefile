# Build the hftbook native shared library (C++17, no Python headers).
CXX ?= clang++
CXXFLAGS ?= -O3 -std=c++17 -fPIC -fvisibility=hidden -DNDEBUG -flto

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
LIB := ../libhftbook.dylib
SHARED_FLAGS := -shared
ARCH ?= -arch arm64
else
LIB := ../libhftbook.so
SHARED_FLAGS := -shared
ARCH ?=
endif

.PHONY: lib clean

lib: $(LIB)

$(LIB): hft_abi.cpp hft_core.hpp
	$(CXX) $(CXXFLAGS) $(ARCH) $(SHARED_FLAGS) hft_abi.cpp -o $(LIB)

clean:
	rm -f $(LIB)
