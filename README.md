# Java Serialization Static Audit Library

A zero-third-party-dependency C++17 library for statically auditing Java Object
Serialization streams before a firewall, message gateway, or binary audit host
allows them to reach a JVM.

The library never starts a JVM, loads classes, deserializes objects, or invokes
application code. It performs a bounded big-endian recursive-descent parse of
the `0xACED 0x0005` stream and runs four read-only detectors over the resulting
model.

## Features

- Validates `STREAM_MAGIC` (`0xACED`) and `STREAM_VERSION` (`0x0005`).
- Covers every protocol type code:
  `TC_NULL`, `TC_REFERENCE`, `TC_CLASSDESC`, `TC_OBJECT`, `TC_STRING`,
  `TC_ARRAY`, `TC_CLASS`, `TC_BLOCKDATA`, `TC_ENDBLOCKDATA`, `TC_RESET`,
  `TC_BLOCKDATALONG`, `TC_EXCEPTION`, `TC_LONGSTRING`, `TC_PROXYCLASSDESC`,
  and `TC_ENUM`.
- Maintains the wire handle table starting at `0x007E0000`, including reset
  generations and historical handle reuse.
- Skips primitive fields, object fields, inheritance chains, class annotations,
  `writeObject` block data, and `Externalizable` block contexts using descriptor
  information.
- Detects configurable gadget class names, `serialVersionUID` values, proxy
  interfaces, and non-whitelisted class prefixes.
- Detects conflicting `SC_SERIALIZABLE` / `SC_EXTERNALIZABLE` / `SC_ENUM`
  flags, enum descriptors with fields, unknown flag bits, and duplicate field
  names.
- Validates references for below-base handles, forward handles, incompatible
  handle kinds, class-descriptor cycles, and object-graph cycles.
- Computes bounded DAG unfolding/path amplification and enforces array length,
  recursion depth, node, and edge budgets.
- Reports `TC_RESET` events and pre/post-reset handle-number reuse; strict reset
  policy turns reset events into blocking findings.
- Every finding includes a byte offset, stable code name, severity, message, and
  diagnostic detail.
- Detectors can run sequentially or as four parallel `std::async` passes.

## Build and Test

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The CMake project builds:

- `gsb_jsersec`: static library with the public header
  `include/gsb/java_serialization.hpp`.
- `gsb_jsersec_tests`: self-contained unit test executable using generated binary
  stream fixtures; registered with CTest as
  `java_serialization_static_audit`.
- `jsaudit`: optional command-line host for auditing a file or standard input.

On macOS environments where `/usr/bin/ar` and `/usr/bin/ranlib` are Xcode
command-line shims, the CMake file prefers the real tools under
`/Library/Developer/CommandLineTools/usr/bin` when present.

## Embedding API

```cpp
#include "gsb/java_serialization.hpp"

#include <vector>

using namespace gsb::jser;

AuditConfig config;
config.gadget_class_names.push_back("com.evil.Gadget");
config.gadget_serial_uids.push_back("0x0123456789ABCDEF");
config.gadget_proxy_interfaces.push_back("com.evil.ProxyInterface");
config.enforce_whitelist = true;
config.allowed_class_prefixes.push_back("com.example.");
config.max_array_length = 10000;
config.max_dag_unfolded_occurrences = 100000;
config.reset_policy = ResetPolicy::Strict;

AuditReport report = audit_stream(stream.data(), stream.size(), config);

if (!report.parsed || report.blocked()) {
    for (const Finding& finding : report.findings) {
        std::cerr << finding.code_name
                  << " at offset " << finding.offset
                  << ": " << finding.message << '\n';
    }
}
```

## Command Line

```sh
cmake --build build --target jsaudit
build/jsaudit --strict-reset build/sample.bin
cat stream.bin | build/jsaudit --gadget-class=com.evil.Gadget -
```

Exit codes are `0` for `ALLOW`, `3` for `REVIEW`, `2` for `BLOCK`, and `1`
for usage or input errors.

## Detection Groups

The vector overload is also available:

```cpp
AuditReport report = audit_stream(stream, config);
```

`Verdict::Allow` means no protocol failure and no warning/critical finding.
`Verdict::Review` means parser completed with at least one warning.
`Verdict::Block` means the stream is malformed/truncated or has at least one
critical security/resource finding.

## Detection Groups

- `ClassSecurityDetector`: gadget signatures, whitelist policy, class/proxy
  descriptors, flags, enum layout, and duplicate fields.
- `HandleIntegrityDetector`: reference resolution, handle kind checks, super
  descriptor cycles, and data-graph cycles.
- `ResourceAmplificationDetector`: array red lines, depth/node budget issues
  raised by the parser, and bounded DAG expansion metrics.
- `ResetSmugglingDetector`: reset policy, reset events, and cross-generation
  handle reuse.
- `StreamParser`: framing, truncation, invalid type codes, block closure, and
  trailing-byte rejection.

## Test Coverage

The unit tests generate real big-endian protocol bytes with a small stream
builder and verify:

- Legal simple objects, string fields, primitive arrays, custom block data,
  long strings, `TC_CLASS`, and `TC_EXCEPTION`.
- Legal repeated class descriptors through `TC_REFERENCE`.
- Gadget class/UID/proxy detection and whitelist enforcement.
- Invalid magic/version/tag, truncation, unclosed block, unexpected end block,
  and trailing hidden bytes.
- Out-of-range and forward references plus handle kind misuse.
- Self-referential `superClassDesc` and object cycles.
- Shared-handle DAG exponential expansion and oversized `TC_ARRAY`.
- Serializable/Externalizable flag conflict, enum fields, and duplicate field
  names.
- `TC_RESET` audit, strict blocking, ignore mode, and handle reuse after reset.
- Detector enable/disable behavior.

## Layout

```text
include/gsb/java_serialization.hpp   Public C++17 API and configuration
src/byte_reader.hpp                 Bounded big-endian reader and Modified UTF-8
src/model.hpp                       Parser graph, handle, reference, and report model
src/stream_parser.hpp/.cpp         Protocol parser and handle/frame state
src/detectors.hpp/.cpp              Four detectors and bounded DAG analysis
src/auditor.cpp                    Public audit entry point and report aggregation
tools/jsaudit.cpp                  Optional command-line audit host
tests/stream_builder.hpp            Binary fixture builder
tests/test_java_serialization.cpp   CTest unit coverage
CMakeLists.txt                      Library, tests, Threads, and CTest
```
