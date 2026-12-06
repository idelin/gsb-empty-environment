# Convenience wrapper around the CMake build. The library itself is built with
# CMake (see CMakeLists.txt); this target is optional. Override BUILD_DIR or
# CMAKE_GENERATOR as needed, e.g. `make test BUILD_DIR=/tmp/gsb-build`.

BUILD_DIR ?= build
CMAKE ?= cmake
CTEST ?= ctest

.PHONY: all configure build test demo clean

all: build

configure:
	$(CMAKE) -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=Release

build: configure
	$(CMAKE) --build $(BUILD_DIR) -j

test: build
	$(CTEST) --test-dir $(BUILD_DIR) --output-on-failure

demo: build
	./$(BUILD_DIR)/gsb_demo

clean:
	rm -rf $(BUILD_DIR)
