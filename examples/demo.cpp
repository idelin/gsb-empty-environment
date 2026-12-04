// Minimal end-to-end usage walkthrough for the embeddable TOAST library.
// Build: cmake --build build --target toast_demo && ./build/toast_demo

#include "toast/engine.h"
#include "toast/row_codec.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace toast;

namespace {

Bytes repeatedPayload(std::size_t length, char period) {
    Bytes data(length);
    for (std::size_t i = 0; i < length; ++i) {
        data[i] = static_cast<std::uint8_t>(period + static_cast<char>(i % 7));
    }
    return data;
}

}  // namespace

int main() {
    ToastEngine engine;  // Defaults: threshold/target 2000, chunk 1996, gain 0.25.

    std::vector<ColumnInput> row;
    row.push_back({StorageStrategy::Plain,
                   Bytes(64, static_cast<std::uint8_t>('P')), false});
    row.push_back({StorageStrategy::Extended, repeatedPayload(20000, 'A'), false});
    row.push_back({StorageStrategy::External, repeatedPayload(9000, 'X'), false});
    row.push_back({StorageStrategy::Main, repeatedPayload(12000, 'M'), false});

    EncodedRow encoded = engine.encodeRow(row);
    RowGuard guard(engine, encoded);

    std::cout << "status=" << static_cast<int>(encoded.status)
              << " tuple_size=" << encoded.storedSize() << " bytes\n";
    for (std::size_t i = 0; i < encoded.columns.size(); ++i) {
        const EncodedColumn& column = encoded.columns[i];
        std::cout << "  column " << i << " strategy=" << toString(column.strategy)
                  << " kind=" << static_cast<int>(column.kind)
                  << " stored=" << column.storedSize() << '\n';
        if (column.kind == ColumnKind::External) {
            std::cout << "    pointer: raw=" << column.pointer.rawSize
                      << " ext=" << column.pointer.extSize
                      << " value_id=" << column.pointer.valueId
                      << " rel=" << column.pointer.toastRelId
                      << " algo=" << toString(column.pointer.algo)
                      << " chunks=" << engine.toastTable().chunkCount(column.pointer.valueId)
                      << " loads=" << engine.toastTable().chunkLoads() << '\n';
        }
    }

    // Chunk-local substring read on the uncompressed EXTERNAL column.
    engine.toastTable().resetChunkLoads();
    const Bytes piece = engine.readSubstring(encoded.columns[2], 5000, 100);
    std::cout << "external substring [5000,5100) -> " << piece.size()
              << " bytes, chunks loaded=" << engine.toastTable().chunkLoads() << '\n';

    // Round-trip the tuple image (as an embedding engine would persist it).
    Bytes image = serializeEncodedRow(encoded);
    EncodedRow restored = deserializeEncodedRow(image);
    // `restored` is a decoded view of the same pointers; it does not own
    // references, so it must not be deleted (the `guard` above owns them).
    const Bytes full = engine.readColumn(restored.columns[1]);
    std::cout << "row image=" << image.size()
              << " bytes; EXTENDED column round-trips to " << full.size() << " bytes\n";
    return 0;
}
