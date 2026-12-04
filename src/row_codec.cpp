#include "toast/row_codec.h"

#include <cstring>

namespace toast {

namespace {

constexpr std::uint8_t kRowMagic[8] = {'T', 'O', 'A', 'S', 'T', 'R', 'O', 'W'};
constexpr std::uint16_t kRowVersion = 1u;

class Writer {
public:
    void writeU8(std::uint8_t value) { out_.push_back(value); }

    void writeU16(std::uint16_t value) {
        out_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        out_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    }

    void writeU32(std::uint32_t value) {
        std::uint8_t bytes[4] = {0, 0, 0, 0};
        putU32Le(bytes, value);
        out_.insert(out_.end(), bytes, bytes + 4);
    }

    void writeBytes(const Bytes& bytes) {
        out_.insert(out_.end(), bytes.begin(), bytes.end());
    }

    Bytes finish() { return std::move(out_); }

private:
    Bytes out_;
};

class Reader {
public:
    explicit Reader(ByteView view) : view_(view) {}

    std::uint8_t readU8() {
        require(1u);
        return view_[pos_++];
    }

    std::uint16_t readU16() {
        require(2u);
        const std::uint32_t value =
            static_cast<std::uint32_t>(view_[pos_]) |
            (static_cast<std::uint32_t>(view_[pos_ + 1]) << 8);
        pos_ += 2;
        return static_cast<std::uint16_t>(value);
    }

    std::uint32_t readU32() {
        require(4u);
        const std::uint32_t value = getU32Le(view_.data() + pos_);
        pos_ += 4;
        return value;
    }

    ByteView readBytes(std::uint32_t length) {
        require(static_cast<std::size_t>(length));
        ByteView result(view_.data() + pos_, static_cast<std::size_t>(length));
        pos_ += static_cast<std::size_t>(length);
        return result;
    }

    bool exhausted() const noexcept { return pos_ == view_.size(); }

private:
    void require(std::size_t count) const {
        if (pos_ + count > view_.size()) {
            throw ToastError(ErrorCode::CorruptData,
                             "row image: unexpected end of data");
        }
    }

    ByteView view_;
    std::size_t pos_ = 0;
};

StorageStrategy parseStrategy(std::uint8_t value) {
    if (value > static_cast<std::uint8_t>(StorageStrategy::Main)) {
        throw ToastError(ErrorCode::CorruptData, "row image: bad strategy tag");
    }
    return static_cast<StorageStrategy>(value);
}

ColumnKind parseKind(std::uint8_t value) {
    if (value > static_cast<std::uint8_t>(ColumnKind::External)) {
        throw ToastError(ErrorCode::CorruptData, "row image: bad column kind tag");
    }
    return static_cast<ColumnKind>(value);
}

CompressionAlgo parseAlgo(std::uint8_t value) {
    if (value > static_cast<std::uint8_t>(CompressionAlgo::Pglz)) {
        throw ToastError(ErrorCode::CorruptData, "row image: bad algorithm tag");
    }
    return static_cast<CompressionAlgo>(value);
}

}  // namespace

Bytes serializeEncodedRow(const EncodedRow& row) {
    Writer writer;
    writer.writeBytes(Bytes(kRowMagic, kRowMagic + sizeof(kRowMagic)));
    writer.writeU16(kRowVersion);
    if (row.columns.size() > static_cast<std::size_t>(UINT16_MAX)) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "serializeEncodedRow: too many columns");
    }
    writer.writeU16(static_cast<std::uint16_t>(row.columns.size()));

    for (const EncodedColumn& column : row.columns) {
        writer.writeU8(static_cast<std::uint8_t>(column.strategy));
        writer.writeU8(static_cast<std::uint8_t>(column.kind));
        writer.writeU8(static_cast<std::uint8_t>(column.inlineAlgo));
        writer.writeU32(column.rawSize);

        if (column.kind == ColumnKind::External) {
            writer.writeBytes(column.pointer.encode());
        } else {
            writer.writeU32(checkedU32(column.inlineBytes.size()));
            writer.writeBytes(column.inlineBytes);
        }
    }
    return writer.finish();
}

EncodedRow deserializeEncodedRow(ByteView image) {
    if (image.size() < sizeof(kRowMagic) + 2u + 2u) {
        throw ToastError(ErrorCode::CorruptData,
                         "row image: too short for header");
    }
    if (std::memcmp(image.data(), kRowMagic, sizeof(kRowMagic)) != 0) {
        throw ToastError(ErrorCode::CorruptData, "row image: bad magic");
    }

    Reader reader(image);
    reader.readBytes(sizeof(kRowMagic));  // skip magic
    const std::uint16_t version = reader.readU16();
    if (version != kRowVersion) {
        throw ToastError(ErrorCode::CorruptData, "row image: unsupported version");
    }
    const std::uint16_t count = reader.readU16();

    EncodedRow row;
    row.columns.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        EncodedColumn column;
        column.strategy = parseStrategy(reader.readU8());
        column.kind = parseKind(reader.readU8());
        column.inlineAlgo = parseAlgo(reader.readU8());
        column.rawSize = reader.readU32();

        if (column.kind == ColumnKind::External) {
            ByteView pointerWire = reader.readBytes(ToastPointer::WIRE_SIZE);
            column.pointer = ToastPointer::decode(pointerWire);
            column.inlineAlgo = column.pointer.algo;
        } else {
            const std::uint32_t payloadLength = reader.readU32();
            ByteView payload = reader.readBytes(payloadLength);
            column.inlineBytes.assign(payload.data(),
                                      payload.data() + payload.size());
        }
        row.columns.push_back(std::move(column));
    }

    if (!reader.exhausted()) {
        throw ToastError(ErrorCode::CorruptData,
                         "row image: trailing bytes after column data");
    }
    row.status = EncodeStatus::Ok;
    return row;
}

}  // namespace toast
