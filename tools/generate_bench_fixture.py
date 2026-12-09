#!/usr/bin/env python3
"""Generate a deterministic, uncompressed MCAP benchmark archive.

The generator streams records to disk and never builds the complete archive in
memory.  It uses only the Python standard library.
"""

from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path

MAGIC = bytes([0x89]) + b"MCAP0\r\n"
OP_HEADER = 0x01
OP_SCHEMA = 0x03
OP_CHANNEL = 0x04
OP_MESSAGE = 0x05
OP_CHUNK = 0x06
OP_DATA_END = 0x0F
OP_FOOTER = 0x02


def record(opcode: int, body: bytes) -> bytes:
    return struct.pack("<BQ", opcode, len(body)) + body


def string(value: str) -> bytes:
    raw = value.encode("utf-8")
    return struct.pack("<I", len(raw)) + raw


def field_bytes(value: bytes) -> bytes:
    return struct.pack("<I", len(value)) + value


def message_body(channel_id: int, sequence: int, timestamp: int,
                 payload: bytes) -> bytes:
    return (
        struct.pack("<HIQQ", channel_id, sequence, timestamp, timestamp + 1)
        + field_bytes(payload)
    )


def write_fixture(path: Path, target_mib: int, messages_per_chunk: int,
                  payload_size: int) -> tuple[int, int]:
    target_bytes = target_mib * 1024 * 1024
    payload = bytes((index * 31 + 7) & 0xFF for index in range(payload_size))
    chunks = 0
    messages = 0
    timestamp = 1_000_000_000

    with path.open("wb") as output:
        output.write(MAGIC)
        output.write(record(OP_HEADER, string("bench") + string("mcap-bench")))

        schema_body = struct.pack("<H", 1) + string("sensor.payload") + string(
            "raw"
        ) + field_bytes(b"benchmark payload")
        output.write(record(OP_SCHEMA, schema_body))

        channel_body = (
            struct.pack("<HH", 1, 1)
            + string("/sensor/bench")
            + string("raw")
            + struct.pack("<I", 0)
        )
        output.write(record(OP_CHANNEL, channel_body))

        while output.tell() < target_bytes:
            inner = bytearray()
            chunk_start = timestamp
            for sequence in range(messages_per_chunk):
                inner.extend(
                    record(
                        OP_MESSAGE,
                        message_body(1, messages + sequence, timestamp, payload),
                    )
                )
                timestamp += 1000
            chunk_end = timestamp - 1000
            messages += messages_per_chunk

            crc = zlib.crc32(inner) & 0xFFFFFFFF
            chunk_body = (
                struct.pack(
                    "<QQQI",
                    chunk_start,
                    chunk_end,
                    len(inner),
                    crc,
                )
                + struct.pack("<I", 0)
                + struct.pack("<Q", len(inner))
                + bytes(inner)
            )
            output.write(record(OP_CHUNK, chunk_body))
            chunks += 1

        output.write(record(OP_DATA_END, struct.pack("<I", 0)))
        output.write(record(OP_FOOTER, struct.pack("<QQI", 0, 0, 0)))
        output.write(MAGIC)
        return output.tell(), chunks


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="output MCAP path")
    parser.add_argument("--mib", type=int, default=256,
                        help="approximate target size in MiB")
    parser.add_argument("--messages-per-chunk", type=int, default=4096)
    parser.add_argument("--payload-size", type=int, default=256)
    args = parser.parse_args()

    size, chunks = write_fixture(
        args.output,
        max(1, args.mib),
        max(1, args.messages_per_chunk),
        max(1, args.payload_size),
    )
    print(f"wrote {args.output} bytes={size} chunks={chunks} "
          f"messages={chunks * args.messages_per_chunk}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
