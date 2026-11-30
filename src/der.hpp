// der.hpp - strict DER cursor used by the Name Constraints library.
#ifndef NC_DER_HPP
#define NC_DER_HPP

#include <cstdint>
#include <cstddef>
#include <vector>

#include "nc/name_constraints.hpp"

namespace nc {
namespace der {

// ASN.1 universal tags referenced by the parser.
constexpr uint8_t kTagBoolean = 0x01;
constexpr uint8_t kTagInteger = 0x02;
constexpr uint8_t kTagBitString = 0x03;
constexpr uint8_t kTagOctetString = 0x04;
constexpr uint8_t kTagNull = 0x05;
constexpr uint8_t kTagOid = 0x06;
constexpr uint8_t kTagUtf8String = 0x0C;
constexpr uint8_t kTagPrintableString = 0x13;
constexpr uint8_t kTagTeletexString = 0x14;
constexpr uint8_t kTagIa5String = 0x16;
constexpr uint8_t kTagUtcTime = 0x17;
constexpr uint8_t kTagGeneralizedTime = 0x18;
constexpr uint8_t kTagBmpString = 0x1E;
constexpr uint8_t kTagSequence = 0x30;
constexpr uint8_t kTagSet = 0x31;

// A non-owning read cursor over a DER byte string. Every method advances the
// cursor or reports an error; encodings must be exactly consumed.
class Cursor {
public:
    Cursor() : end_(nullptr), pos_(nullptr) {}
    Cursor(const uint8_t* data, std::size_t length)
        : end_(data + length), pos_(data) {}

    bool empty() const noexcept { return pos_ == end_; }
    std::size_t remaining() const noexcept {
        return static_cast<std::size_t>(end_ - pos_);
    }
    const uint8_t* data() const noexcept { return pos_; }
    const uint8_t* tail() const noexcept { return end_; }
    void advance(std::size_t n) { pos_ += n; }

    // Reads one full TLV and returns a cursor scoped to its content.
    // expected_tag, when non-negative, must match the TLV tag exactly.
    Error ReadTlv(int expected_tag, Cursor& content);

    // Reads a TLV whose tag is a context-specific constructed/primitive tag.
    Error ReadContextTlv(uint8_t tag_number, bool constructed, Cursor& content);

    // Reads the next tag byte without consuming it.
    Error PeekTag(uint8_t& tag);

    // Skips one complete TLV of any tag.
    Error SkipTlv();

private:
    Error ReadTag(uint8_t& tag);
    Error ReadLength(std::size_t& length);

    const uint8_t* end_;
    const uint8_t* pos_;
};

// Decode an INTEGER TLV that is expected to hold a small non-negative value.
Error ReadUnsignedInteger(Cursor& c, int& value);

// Decode an OID TLV into its raw content octets.
Error ReadOid(Cursor& c, std::vector<uint8_t>& oid);

// Read a primitive string TLV into a byte string.
Error ReadStringBytes(Cursor& c, int expected_tag, std::vector<uint8_t>& out);

}  // namespace der
}  // namespace nc

#endif  // NC_DER_HPP
