#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace apkguard {

// Non-owning view over a contiguous byte buffer.
class ByteView {
 public:
  ByteView() = default;
  ByteView(const uint8_t* data, size_t size) : data_(data), size_(size) {}
  explicit ByteView(const std::vector<uint8_t>& bytes)
      : data_(bytes.data()), size_(bytes.size()) {}

  const uint8_t* data() const { return data_; }
  size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }

  ByteView subview(size_t offset, size_t length) const {
    return ByteView(data_ + offset, length);
  }

 private:
  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
};

// Bounds-checked little-endian cursor. Every read is validated against the
// backing buffer; a failed read leaves the cursor unchanged and marks the
// reader as failed so callers can abort parsing without exceptions.
class ByteReader {
 public:
  ByteReader() = default;
  ByteReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}
  explicit ByteReader(const std::vector<uint8_t>& bytes)
      : data_(bytes.data()), size_(bytes.size()) {}
  explicit ByteReader(ByteView view) : data_(view.data()), size_(view.size()) {}

  bool ok() const { return ok_; }
  size_t size() const { return size_; }
  size_t tell() const { return pos_; }
  size_t remaining() const { return pos_ <= size_ ? size_ - pos_ : 0; }
  const uint8_t* data() const { return data_; }

  bool seek(size_t position) {
    if (position > size_) {
      ok_ = false;
      return false;
    }
    pos_ = position;
    return true;
  }

  bool skip(size_t count) {
    if (count > remaining()) {
      ok_ = false;
      return false;
    }
    pos_ += count;
    return true;
  }

  bool need(size_t count) const { return count <= remaining(); }

  bool readU8(uint8_t& value) {
    if (!need(1)) {
      ok_ = false;
      return false;
    }
    value = data_[pos_];
    pos_ += 1;
    return true;
  }

  bool readU16(uint16_t& value) {
    if (!need(2)) {
      ok_ = false;
      return false;
    }
    value = static_cast<uint16_t>(
        static_cast<uint16_t>(data_[pos_]) |
        (static_cast<uint16_t>(data_[pos_ + 1]) << 8));
    pos_ += 2;
    return true;
  }

  bool readU32(uint32_t& value) {
    if (!need(4)) {
      ok_ = false;
      return false;
    }
    value = static_cast<uint32_t>(data_[pos_]) |
            (static_cast<uint32_t>(data_[pos_ + 1]) << 8) |
            (static_cast<uint32_t>(data_[pos_ + 2]) << 16) |
            (static_cast<uint32_t>(data_[pos_ + 3]) << 24);
    pos_ += 4;
    return true;
  }

  bool readU64(uint64_t& value) {
    if (!need(8)) {
      ok_ = false;
      return false;
    }
    value = 0;
    for (int i = 0; i < 8; ++i) {
      value |= static_cast<uint64_t>(data_[pos_ + static_cast<size_t>(i)])
               << (8 * i);
    }
    pos_ += 8;
    return true;
  }

  // Returns a pointer directly into the backing buffer (zero copy).
  bool readBytes(size_t length, const uint8_t*& out) {
    if (!need(length)) {
      ok_ = false;
      return false;
    }
    out = data_ + pos_;
    pos_ += length;
    return true;
  }

  bool readBytes(size_t length, std::vector<uint8_t>& out) {
    const uint8_t* ptr = nullptr;
    if (!readBytes(length, ptr)) return false;
    out.assign(ptr, ptr + length);
    return true;
  }

  bool readView(size_t length, ByteView& out) {
    const uint8_t* ptr = nullptr;
    if (!readBytes(length, ptr)) return false;
    out = ByteView(ptr, length);
    return true;
  }

  // Reads a uint64-length-prefixed byte blob (the APK signature block
  // convention). The returned view excludes the 8-byte length prefix.
  bool readLengthPrefixed(ByteView& out) {
    uint64_t length = 0;
    if (!readU64(length)) return false;
    if (length > static_cast<uint64_t>(remaining())) {
      ok_ = false;
      return false;
    }
    return readView(static_cast<size_t>(length), out);
  }

  bool readLengthPrefixed(std::vector<uint8_t>& out) {
    ByteView view;
    if (!readLengthPrefixed(view)) return false;
    out.assign(view.data(), view.data() + view.size());
    return true;
  }

  // Reads a uint32-length-prefixed blob, the framing used inside the APK
  // Signature Scheme v2/v3 block value (the outer signing-block container
  // itself uses uint64 pair/block sizes).
  bool readLengthPrefixedU32(ByteView& out) {
    uint32_t length = 0;
    if (!readU32(length)) return false;
    if (static_cast<uint64_t>(length) > static_cast<uint64_t>(remaining())) {
      ok_ = false;
      return false;
    }
    return readView(static_cast<size_t>(length), out);
  }

  bool readLengthPrefixedU32(std::vector<uint8_t>& out) {
    ByteView view;
    if (!readLengthPrefixedU32(view)) return false;
    out.assign(view.data(), view.data() + view.size());
    return true;
  }

  // Creates a bounded reader over exactly the next `length` bytes.
  bool readSubReader(size_t length, ByteReader& sub) {
    ByteView view;
    if (!readView(length, view)) return false;
    sub = ByteReader(view.data(), view.size());
    return true;
  }

 private:
  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
  size_t pos_ = 0;
  bool ok_ = true;
};

// Little-endian byte writer used by the synthetic APK builder and tests.
class ByteWriter {
 public:
  ByteWriter() = default;
  explicit ByteWriter(size_t reserveBytes) { buffer_.reserve(reserveBytes); }

  const std::vector<uint8_t>& buffer() const { return buffer_; }
  std::vector<uint8_t> take() { return std::move(buffer_); }
  size_t size() const { return buffer_.size(); }
  const uint8_t* data() const { return buffer_.data(); }

  void writeU8(uint8_t value) { buffer_.push_back(value); }

  void writeU16(uint16_t value) {
    buffer_.push_back(static_cast<uint8_t>(value & 0xffu));
    buffer_.push_back(static_cast<uint8_t>((value >> 8) & 0xffu));
  }

  void writeU32(uint32_t value) {
    buffer_.push_back(static_cast<uint8_t>(value & 0xffu));
    buffer_.push_back(static_cast<uint8_t>((value >> 8) & 0xffu));
    buffer_.push_back(static_cast<uint8_t>((value >> 16) & 0xffu));
    buffer_.push_back(static_cast<uint8_t>((value >> 24) & 0xffu));
  }

  void writeU64(uint64_t value) {
    for (int i = 0; i < 8; ++i) {
      buffer_.push_back(static_cast<uint8_t>(
          (value >> (8 * i)) & 0xffULL));
    }
  }

  void writeBytes(const uint8_t* data, size_t length) {
    if (length != 0 && data != nullptr) {
      buffer_.insert(buffer_.end(), data, data + length);
    }
  }

  void writeBytes(const std::vector<uint8_t>& bytes) {
    writeBytes(bytes.data(), bytes.size());
  }

  void writeString(const std::string& text) {
    writeBytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  }

  void writePadding(size_t count, uint8_t fill = 0) {
    buffer_.insert(buffer_.end(), count, fill);
  }

  // Writes a uint64-length-prefixed blob.
  void writeLengthPrefixed(const uint8_t* data, size_t length) {
    writeU64(static_cast<uint64_t>(length));
    writeBytes(data, length);
  }

  void writeLengthPrefixed(const std::vector<uint8_t>& bytes) {
    writeLengthPrefixed(bytes.data(), bytes.size());
  }

  void writeLengthPrefixedU32(const uint8_t* data, size_t length) {
    writeU32(static_cast<uint32_t>(length));
    writeBytes(data, length);
  }

  void writeLengthPrefixedU32(const std::vector<uint8_t>& bytes) {
    writeLengthPrefixedU32(bytes.data(), bytes.size());
  }

  // Patches a little-endian uint32 at an existing offset.
  void patchU32(size_t offset, uint32_t value) {
    if (offset + 4 > buffer_.size()) return;
    buffer_[offset] = static_cast<uint8_t>(value & 0xffu);
    buffer_[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xffu);
    buffer_[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xffu);
    buffer_[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xffu);
  }

 private:
  std::vector<uint8_t> buffer_;
};

inline uint32_t readLeU32(const uint8_t* p) {
  uint32_t value = 0;
  std::memcpy(&value, p, sizeof(value));
  // The target architectures of this library are little-endian, but decode
  // explicitly to remain correct everywhere.
  return (static_cast<uint32_t>(p[0])) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

}  // namespace apkguard
