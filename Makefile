# Top-level entry points for the hftbook delivery.
PYTHON ?= python3

.PHONY: native check test bench cpp-test cpp-full cpp-bench clean

native:
	$(MAKE) -C hftbook/native lib

check: native
	$(PYTHON) check.py

test:
	$(PYTHON) tests/test_engine.py

bench: native
	$(PYTHON) bench.py

bench-legacy: native
	$(PYTHON) bench.py --legacy

cpp-test:
	$(MAKE) -C native_test test

cpp-full:
	$(MAKE) -C native_test full

cpp-bench:
	$(MAKE) -C native_test bench

clean:
	$(MAKE) -C hftbook/native clean
