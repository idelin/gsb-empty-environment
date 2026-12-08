PYTHON ?= python3

.PHONY: build test verify bench clean c-check

build:
	$(PYTHON) setup.py build_ext --inplace

verify: build
	$(PYTHON) verify.py

test: build
	$(PYTHON) -m unittest discover -s tests -v

pytest: build
	$(PYTHON) -m pytest tests -v

bench: build
	$(PYTHON) benchmark.py

bench-full: build
	$(PYTHON) benchmark.py --full-numpy

# Standalone C kernel differential/benchmark harness (no Python needed).
c-check:
	mkdir -p build
	clang -O2 -std=gnu11 -Wall -Wextra -I native \
		tools/c_core_check.c native/dtw_core.c -o build/c_core_check -lm
	./build/c_core_check selftest

clean:
	rm -rf build
	find mc_dtw -name '*.so' -delete
	find . -type d -name __pycache__ -prune -exec rm -rf {} +
