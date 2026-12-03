# erofsmini — embeddable EROFS-style block mapping & random-read engine

A small, dependency-free C++17 library that implements the core read path of a
fixed-sized-output compressed read-only image (EROFS architecture): compressed
logical clusters are packed into fixed-size physical clusters, indexed by
Compact/Full extent descriptors, with ztailpacking for the short trailing
cluster and sparse-hole support. Only the C++ standard library is used.

## Concepts mapped

- **Logical cluster vs physical cluster (pcluster).** Every logical cluster is
  exactly `block_size` bytes of file data. Compressed payloads have variable
  length and are packed back-to-back into fixed-size physical blocks.
- **Extent head descriptors.** Each logical cluster has one descriptor:
  - `HEAD1` — first cluster packed in a pcluster; `clusterofs` is its payload
    offset (0 for a fresh block). A frame larger than a block continues into
    additional pclusters; the descriptor records the first block and the reader
    walks the contiguous continuation chain.
  - `HEAD2` — second cluster packed into the tail of the same pcluster;
    `clusterofs > 0` points at its payload inside that physical block.
  - `PLAIN` — incompressible cluster stored uncompressed 1:1 in its own block
    (`clusterofs == 0`), or an inline tail marker.
  - `HOLE` — sparse cluster with no physical block; reads return zeroes with
    zero device I/O.
- **Ztailpacking.** When enabled, a final cluster shorter than `block_size` is
  stored inline immediately after the inode header instead of wasting a whole
  physical block. Its descriptor carries the inline flag; the tail length is
  stored in Full descriptors and derived from the file size for Compact ones.
- **On-demand partial decompression.** A read never decompresses unrelated
    prefix clusters. Compressed decoding is streaming and driven from the exact
    descriptor (`blkaddr` + `clusterofs`); only the requested `[offset,len)`
    slice is copied out while the cluster window is reconstructed internally.

## On-disk format (little-endian)

All multi-byte integers are little-endian and serialized byte-by-byte, so the
format is portable across hosts.

### Descriptor slots

Compact (8 bytes):

| word | bits    | field |
|------|---------|-------|
| 0    | 0..10   | `clusterofs` (11-bit byte offset) |
| 0    | 11      | inline-tail flag |
| 0    | 12..13  | head type (0 HEAD1, 1 HEAD2, 2 PLAIN, 3 HOLE) |
| 1    | 0..31   | physical block number (`0xFFFFFFFF` for a hole) |

Full (16 bytes): the same first 8 bytes, plus `tail_len` and a reserved word.

### Image layout

```
[ superblock ][ inode block(s) + optional inline tail ][ extent table ][ packed data blocks ]
```

The builder packs data first, then shifts every data block down by the metadata
size, so the superblock always owns block 0 and no payload is ever overwritten.

## Built-in codec (`lzcodec`)

A self-contained, deterministic byte-aligned LZ77/RLE codec (no bit packing):

- frames start with a method byte (`0` raw, `1` LZ77) and the original length;
- literal runs, short/long back-reference matches, and an explicit end marker;
- runs of equal bytes compress to distance-1 matches (RLE behaviour);
- if compression does not shrink a cluster, a raw frame is emitted instead;
- the streaming `Decoder` accepts frames split across pclusters and ignores
  padding after end-of-stream, which is what makes continuation work.

## Library surface

- `IDevice` — implement `readBlock`/`writeBlock` to embed the engine on flash,
  a SPI chip, a hosted file, etc. `MemoryDevice` and `FileDevice` are provided.
- `ImageBuilder` — `addCluster(data, is_hole)`, `addTail(bytes)`, `build()`.
- `ImageReader` — `open(device)`, `pread(offset, dst, len)`, `readAll()`,
  plus descriptor introspection for tests and tooling.

## Build & test

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/erofsmini_demo
```

The suite covers codec round-trips (including RLE/LZ and streaming slices),
random windows across multiple compressed clusters at 512/1024/4096 block
sizes, both descriptor formats, ztailpacking on/off, hole zero-fill with no I/O,
cross-cluster/cross-tail boundary splicing, multi-pcluster continuation with
physical-block isolation, and a file-backed device round-trip.
