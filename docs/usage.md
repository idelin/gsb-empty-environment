# ECOFF Static Vulnerability Scanner

`ecoff_scan` is a C++17-only static analysis library for Tru64/DEC Alpha and
MIPS ECOFF containers. It is intended for image ingestion gates and as a
pre-disassembly validation module. It does not execute the binary and never
uses untrusted offsets as raw pointers.

## Build and test

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The command-line scanner is `build/ecoff-scan`:

```sh
./build/ecoff-scan sample.ecoff
./build/ecoff-scan --no-graph image-a.ecoff image-b.ecoff
./build/ecoff-scan --reject-warnings --max-input=134217728 image.ecoff
```

The CLI prints a human-readable report and returns `1` when the verdict is
`REJECTED`, otherwise `0`.

## Embedding API

```cpp
#include "ecoff_scan/ecoff_scanner.hpp"

std::vector<std::uint8_t> image = read_image();
ecoff_scan::ScanOptions options;
options.analyze_reference_graph = true;

const ecoff_scan::ScanReport report =
    ecoff_scan::scan_ecoff(image.data(), image.size(), options);

if (report.verdict == ecoff_scan::Verdict::Rejected) {
    for (const ecoff_scan::Finding &finding : report.findings) {
        // finding.code, finding.severity, finding.message, finding.range
    }
    reject_image();
}
```

`scan_ecoff_file(path, options)` reads a file through the standard library.
`looks_like_ecoff(data, size)` performs only the supported-magic prefix check.

## Covered checks

- File header magic and endian detection for common MIPS ECOFF and Tru64
  Alpha ECOFF magic values, including little/big MIPS variants and Alpha
  `0x0183`, BSD Alpha `0x0185`, and compressed Alpha `0x0188`.
- Classic 20-byte MIPS file headers and 24-byte Alpha file headers with
  64-bit symbol pointers.
- Optional-header presence, magic, and declared extent.
- Classic 40-byte and Alpha 64-byte section headers.
- Section raw-data, relocation-table, and line-table ranges against the image
  size, with checked count/record-size multiplication and offset addition.
- Overlap detection for section raw, relocation, and line file intervals using
  an O(n log n) sweep.
- MIPS 8-byte and Alpha 16-byte relocation record bounds, target section
  virtual/relative address checks, and symbol-index range checks.
- Classic 96-byte `HDRR` and the observed Alpha 144-byte external `HDRR`
  layout, including `magicSym=0x7009` and Alpha `magicSym2=0x1992`.
- Bounds validation for `HDRR` line, dense-number, procedure, local-symbol,
  optimization, auxiliary, string, file-descriptor, relative-file, and
  external-symbol subtables.
- Overlap detection for `HDRR` subtable intervals.
- Local/external symbol string indices, auxiliary indices, external file
  descriptor indices, and relocation symbol indices.
- Bounded iterative symbol/auxiliary reference-graph traversal with three-color
  cycle detection and configurable node/record caps. A cycle produces
  `REFERENCE_CYCLE` and rejects the image.

## Safety model

Every multi-byte integer is decoded from explicit bytes. Every table access is
predicated by a bounds check against the supplied buffer length. Offset and
count products use checked 64-bit arithmetic. Graph traversal is iterative and
uses explicit visit state, so a cyclic or extremely large reference graph
cannot cause recursive stack growth or unbounded pointer chasing.

The built-in test suite includes valid little-endian and big-endian MIPS
images, a valid Alpha layout, truncated images, invalid magic, out-of-bounds
section and `HDRR` ranges, overlapping section intervals, bad HDRR magic,
auxiliary reference cycles, invalid symbol indices, and deterministic mutation
campaigns. It is also verified under AddressSanitizer and
UndefinedBehaviorSanitizer.

## Optional fuzz target

When a libFuzzer runtime is available:

```sh
cmake -S . -B build-fuzz -DECOFF_BUILD_FUZZ=ON
cmake --build build-fuzz -j
./build-fuzz/ecoff-fuzz corpus/
```
