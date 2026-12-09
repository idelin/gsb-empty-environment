# STDF v4 Streaming Parser

A dependency-free C++17 library for incrementally parsing semiconductor ATE
STDF v4 binary streams. It accepts arbitrary `feed()` chunk boundaries,
reassembles record headers and bodies, decodes the field encodings used by
wafer/part/parametric records, and reports every event with a stream-relative
byte offset.

The library is designed for multi-gigabyte ingest: it never buffers the whole
stream, keeps only the current record (STDF `REC_LEN` is a `U*2`, so at most
65,535 body bytes), and provides a zero-copy fast event API for the hot path.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The CTest suite includes:

- Canonical little-endian and big-endian streams with interleaved stations,
  `D*n` bit fields, packed `N*1` nibble arrays, and all `V*n/GDR` variant codes.
- Exact event-trace equality for every uniform chunk size from 1 through the
  full canonical fixture length and for deterministic random cuts.
- Error offset/category checks for invalid first records, unknown CPU codes,
  length conflicts, invalid variant codes, and truncation.
- A 64 MiB throughput smoke test requiring at least 280 MB/s.
- A 1 GiB tiny-record memory-budget test with a 64 MiB RSS limit.

Run the benchmark manually:

```sh
./build/stdf4_bench --pattern mixed --bytes 1073741824 --chunk 65536 \
  --events 1 --min-mbps 280 --max-rss-mib 64
./build/stdf4_bench --pattern tiny  --bytes 1073741824 --chunk 65536 \
  --events 1 --min-mbps 280 --max-rss-mib 64
```

The command-line dumper uses the file streaming helper:

```sh
./build/stdf_dump path/to/file.stdf
./build/stdf_dump --no-fields path/to/file.stdf
```

## Fast Streaming API

`stdf4::fast::Parser` is the recommended API for a production host. Field views
point directly into the current input chunk or the small reassembly buffer;
they are valid only during the callback. Copy any value or string that must
outlive the callback.

```cpp
#include "stdf4/fast.hpp"

class Sink : public stdf4::fast::Handler {
public:
    void on_record(const stdf4::fast::RecordView& record) override {
        // record.name, record.header.offset, record.head_num,
        // record.site_num / record.site_group are available here.
    }

    void on_field(const stdf4::fast::FieldView& field) override {
        switch (field.type) {
            case stdf4::DataType::U4:
                consume_u32(field.offset, field.uinteger);
                break;
            case stdf4::DataType::R4:
                consume_result(field.offset, field.real);
                break;
            case stdf4::DataType::VariableChar:
                consume_text(field.offset, field.text); // string_view
                break;
            case stdf4::DataType::NibbleArray:
                for (std::uint16_t i = 0; i < field.nibbles.count; ++i) {
                    consume_nibble(field.nibbles.nibble_at(i));
                }
                break;
            case stdf4::DataType::R4Array:
                for (std::uint16_t i = 0; i < field.array.count; ++i) {
                    consume_value(field.array.real_at(i));
                }
                break;
            default:
                break;
        }
    }
};

Sink sink;
stdf4::fast::Parser parser(sink);

for (const auto& chunk : network_chunks) {
    if (parser.feed(chunk.data(), chunk.size()) != stdf4::FeedStatus::Ok) {
        break;
    }
}
parser.finish();

if (parser.has_error()) {
    const stdf4::ParseError& error = parser.error();
    // error.offset is a zero-based absolute stream offset.
    // error.category is a stable machine-readable category.
}
```

For a complete `GDR` record, `FLD_CNT` is emitted as one field and each
dynamic variant is emitted as a `GEN_DATA` field. `field.variant_code` is the
wire type code; the decoded value is available through the corresponding
`FieldView` member.

| Code | STDF type | Decoded view |
|---:|---|---|
| 0 | `B0` | empty |
| 1–3 | `U*1`, `U*2`, `U*4` | `uinteger` |
| 4–6 | `I*1`, `I*2`, `I*4` | `sinteger` |
| 7–8 | `R*4`, `R*8` | `real` |
| 10 | `C*n` | `text` |
| 11 | `B*n` | `bytes` |
| 12 | `D*n` | `bits.bit_count`, `bits.packed` |
| 13 | `N*1` | low nibble in `uinteger` and raw byte in `bytes` |

Codes `9` and every code outside `0..8,10..13` are reported as
`invalid_variant_type_code` at the exact type-code byte.

## Materialized Record API

For tests, tools, or hosts that prefer owned C++ values, `stdf4::Parser` emits
`stdf4::Record` and `stdf4::FieldEvent` objects containing strings, vectors,
bit fields, nibble arrays, numeric arrays, and nested variant elements.

```cpp
#include "stdf4/stdf4.hpp"

class Collector : public stdf4::EventListener {
public:
    std::vector<stdf4::Record> records;

    void on_record(const stdf4::Record& record) override {
        records.push_back(record); // only appropriate for bounded test inputs
    }
};

Collector collector;
stdf4::Parser parser(collector);
parser.feed(bytes.data(), bytes.size());
parser.finish();
```

`stdf4::parse_file()` provides the same push parser over a 1 MiB file buffer.

## Station Context and Yield Labels

`stdf4::StationTracker` in `include/stdf4/station.hpp` keeps per-station
state in a `std::map<StationKey, ...>` keyed by `(HEAD_NUM, SITE_NUM)`.
`PIR` opens a part span, `PRR` closes it with `PART_ID`, bins and
`PART_FLG`, and PTR/MPR records carrying the same key remain associated with
that station. Interleaved stations therefore cannot share a current part
context. `WIR`/`WRR` use `(HEAD_NUM, SITE_GRP)` for wafer context.

The tracker invokes an optional callback with a `PartVerdict` and maintains
started/completed/pass/fail/abort counters without retaining completed parts.
The unit test constructs two simultaneously interleaved stations and verifies
that the two PRR labels and counters are routed correctly.

## Byte Order and Framing

Every record starts with:

```text
REC_LEN  U*2   bytes following the 4-byte header
REC_TYP  U*1
REC_SUB  U*1
```

The mandatory first record is `FAR (0,10)`. Its first body byte, `CPU_TYPE`,
selects the stream byte order:

- `0` (`CPU_TYPE_DEC`, PDP-11/VAX): little-endian.
- `1` (`CPU_TYPE_SPARC`): big-endian.
- `2` (`CPU_TYPE_X86`): little-endian.

The parser reads the first CPU byte before trusting the first `REC_LEN`
byte order, then decodes all later headers and fields with the selected
endianness. `STDF_VER` must be `4` unless `Options::require_stdf_v4` is
disabled.

## Error Reporting

Parsing stops at the first violation and the parser remains in an error state.
The error offset is always the first violating stream byte, using zero-based
offsets from the first input byte.

| `ErrorCode` / category | Trigger |
|---|---|
| `InvalidFirstRecord` / `invalid_first_record` | First record is not `FAR (0,10)`, or unsupported STDF version |
| `UnknownByteOrder` / `unknown_processor_byte_order` | FAR CPU type is not `0`, `1`, or `2` |
| `RecordLengthMismatch` / `record_length_mismatch` | Declared body length disagrees with schema/count/variable-field consumption, including trailing bytes |
| `InvalidVariantType` / `invalid_variant_type_code` | Unknown `V*n/GDR` element type code |
| `TruncatedStream` / `truncated_stream` | EOF in a header, FAR CPU byte, or declared record body |

Chunk boundaries do not change offsets or error positions. A truncated record
at EOF reports the first missing byte; a structurally complete record whose
internal lengths overrun the declared body reports the first field byte that
cannot be satisfied.

## Chunk-Independent Equivalence

The state machine accepts chunks of any size, including one byte and empty
chunks. It first collects the four-byte header, then exactly `REC_LEN` body
bytes before decoding. Variable bit fields, packed nibbles, strings, arrays,
and variant type codes never cause a record to be decoded from a partial field.

For valid streams, the tested chunk schedules produce identical:

- record sequence and record names/codes;
- field order, types, decoded scalar/array/variant values;
- field and record absolute offsets and encoded sizes.

The fast path decodes complete records directly from a supplied buffer when
possible and uses the reassembly state machine only for records crossing chunk
boundaries; both paths share the same schema and offset rules.

## Measured Resources

Measurement environment: Apple clang 21, arm64, CMake Release (`-O3`),
64 KiB feed chunks, field events enabled, deterministic synthetic STDF data.

| Workload | Bytes processed | Throughput | Process max RSS |
|---|---:|---:|---:|
| Tiny `PIR`-dense stream (worst record/field density) | 1 GiB | about 321 MB/s | about 3.6 MiB |
| Mixed WIR/PIR/PTR/MPR/PRR/GDR stream | 1 GiB | about 411 MB/s | about 2.7 MiB |
| 1 GiB tiny memory-budget CTest | 1 GiB | threshold not enforced there | passes `< 64 MiB` |

The library's own persistent state is bounded by one record (< 64 KiB) plus
small station maps. The reported RSS also includes the benchmark process and
its reusable 1 MiB source block. Host callbacks that store every event can
still grow host memory; production ingestion should process and discard or
aggregate events per station.

## Source Layout

- `include/stdf4/stdf4.hpp`: owned event/record model and materializing parser.
- `include/stdf4/fast.hpp`: zero-copy view API and high-throughput parser.
- `include/stdf4/station.hpp`: per-head/site context and yield tracker.
- `src/stdf4.cpp`: materializing parser, schema decoder, file helper.
- `src/stdf4_fast.cpp`: zero-copy framing, direct-buffer fast path, decoder.
- `tests/stdf4_test.cpp`: correctness, chunk equivalence, error and station tests.
- `tests/benchmark.cpp`: throughput and RSS benchmark.
- `tools/stdf_dump.cpp`: streaming STDF dump CLI.
