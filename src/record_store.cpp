#include "calypso/record_store.hpp"

#include <utility>

#include "calypso/apdu.hpp"

namespace calypso {

Bytes fixedRecord(const std::string& text, std::size_t size, Byte fill) {
    if (text.size() > size) {
        throw CalypsoError(ErrorCode::InvalidArgument, "record text exceeds fixed record size");
    }
    Bytes record(size, fill);
    for (std::size_t i = 0; i < text.size(); ++i) {
        record[i] = static_cast<Byte>(text[i]);
    }
    return record;
}

void RecordStore::defineFixedFile(Byte file_id, std::size_t record_size, std::size_t capacity) {
    if (record_size == 0 || capacity == 0 || capacity > 255) {
        throw CalypsoError(ErrorCode::InvalidArgument, "invalid fixed record file geometry");
    }
    RecordFile file;
    file.file_id = file_id;
    file.record_size = record_size;
    file.capacity = capacity;
    files_[static_cast<unsigned>(file_id)] = std::move(file);
}

void RecordStore::putRecord(Byte file_id, Byte record_number, Bytes record) {
    RecordFile& file = mutableFile(file_id);
    if (record_number == 0 || record_number > file.capacity) {
        throw CalypsoError(ErrorCode::InvalidArgument, "record number is outside file capacity");
    }
    if (record.size() != file.record_size) {
        throw CalypsoError(ErrorCode::LengthMismatch, "fixed record length does not match file");
    }
    file.records[record_number] = std::move(record);
}

const RecordFile& RecordStore::file(Byte file_id) const {
    auto iterator = files_.find(static_cast<unsigned>(file_id));
    if (iterator == files_.end()) {
        throw CalypsoError(ErrorCode::InvalidArgument, "record file not found", Sw::kFileNotFound);
    }
    return iterator->second;
}

Bytes RecordStore::readRecord(Byte file_id, Byte record_number) const {
    const RecordFile& record_file = file(file_id);
    auto iterator = record_file.records.find(record_number);
    if (iterator == record_file.records.end()) {
        throw CalypsoError(ErrorCode::InvalidArgument, "record not found", Sw::kRecordNotFound);
    }
    return iterator->second;
}

bool RecordStore::hasRecord(Byte file_id, Byte record_number) const {
    auto file_iterator = files_.find(static_cast<unsigned>(file_id));
    if (file_iterator == files_.end()) return false;
    return file_iterator->second.records.find(record_number) !=
           file_iterator->second.records.end();
}

RecordFile& RecordStore::mutableFile(Byte file_id) {
    auto iterator = files_.find(static_cast<unsigned>(file_id));
    if (iterator == files_.end()) {
        throw CalypsoError(ErrorCode::InvalidArgument, "record file not found", Sw::kFileNotFound);
    }
    return iterator->second;
}

void RecordStore::applyMutation(const RecordMutation& mutation) {
    switch (mutation.operation) {
        case RecordOperation::Update:
            applyUpdate(mutation);
            break;
        case RecordOperation::Append:
            applyAppend(mutation);
            break;
        case RecordOperation::Decrease:
            applyDecrease(mutation);
            break;
        case RecordOperation::Read:
            throw CalypsoError(ErrorCode::InvalidArgument, "read cannot mutate record store");
    }
}

void RecordStore::applyUpdate(const RecordMutation& mutation) {
    RecordFile& record_file = mutableFile(mutation.file_id);
    if (mutation.record_number == 0 || mutation.record_number > record_file.capacity ||
        record_file.records.find(mutation.record_number) == record_file.records.end()) {
        throw CalypsoError(ErrorCode::InvalidArgument, "update target record does not exist",
                           Sw::kRecordNotFound);
    }
    if (mutation.payload.size() != record_file.record_size) {
        throw CalypsoError(ErrorCode::LengthMismatch, "update record length mismatch",
                           Sw::kDataInvalid);
    }
    record_file.records[mutation.record_number] = mutation.payload;
}

void RecordStore::applyAppend(const RecordMutation& mutation) {
    RecordFile& record_file = mutableFile(mutation.file_id);
    if (mutation.payload.size() != record_file.record_size) {
        throw CalypsoError(ErrorCode::LengthMismatch, "append record length mismatch",
                           Sw::kDataInvalid);
    }
    const Byte slot = record_file.append_cursor;
    record_file.records[slot] = mutation.payload;
    record_file.append_cursor = static_cast<Byte>((slot % record_file.capacity) + 1);
}

void RecordStore::applyDecrease(const RecordMutation& mutation) {
    RecordFile& record_file = mutableFile(mutation.file_id);
    auto iterator = record_file.records.find(mutation.record_number);
    if (iterator == record_file.records.end()) {
        throw CalypsoError(ErrorCode::InvalidArgument, "counter record does not exist",
                           Sw::kRecordNotFound);
    }
    Bytes& counter = iterator->second;
    if (counter.size() < 4) {
        throw CalypsoError(ErrorCode::LengthMismatch, "counter record must contain at least 4 bytes",
                           Sw::kDataInvalid);
    }
    const std::size_t balance_offset = counter.size() - 4;
    const std::uint32_t balance = readBeU32(counter.data() + balance_offset);
    if (balance < mutation.amount) {
        throw CalypsoError(ErrorCode::TransactionFailed, "insufficient ticket balance",
                           Sw::kConditionsNotSatisfied);
    }
    const std::uint32_t updated = balance - mutation.amount;
    counter[balance_offset] = static_cast<Byte>((updated >> 24) & 0xFF);
    counter[balance_offset + 1] = static_cast<Byte>((updated >> 16) & 0xFF);
    counter[balance_offset + 2] = static_cast<Byte>((updated >> 8) & 0xFF);
    counter[balance_offset + 3] = static_cast<Byte>(updated & 0xFF);
}

}  // namespace calypso
