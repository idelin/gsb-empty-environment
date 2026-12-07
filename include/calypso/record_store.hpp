#pragma once

#include <map>
#include <cstddef>

#include "calypso/common.hpp"
#include "calypso/transaction.hpp"

namespace calypso {

struct RecordFile {
    Byte file_id = 0;
    std::size_t record_size = 0;
    std::size_t capacity = 0;
    std::map<Byte, Bytes> records;
    Byte append_cursor = 1;
};

// In-memory ISO 7816 record image used by the reference card and tests.
// It models atomic replacement of the complete committed image.
class RecordStore {
public:
    void defineFixedFile(Byte file_id, std::size_t record_size, std::size_t capacity);
    void putRecord(Byte file_id, Byte record_number, Bytes record);

    Bytes readRecord(Byte file_id, Byte record_number) const;
    bool hasRecord(Byte file_id, Byte record_number) const;
    const RecordFile& file(Byte file_id) const;

    void applyMutation(const RecordMutation& mutation);

private:
    RecordFile& mutableFile(Byte file_id);
    void applyUpdate(const RecordMutation& mutation);
    void applyAppend(const RecordMutation& mutation);
    void applyDecrease(const RecordMutation& mutation);

    std::map<unsigned, RecordFile> files_;
};

Bytes fixedRecord(const std::string& text, std::size_t size, Byte fill = 0x00);

}  // namespace calypso
