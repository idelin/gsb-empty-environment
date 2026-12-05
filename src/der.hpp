#ifndef CMP_DER_HPP
#define CMP_DER_HPP

#include "cmp/cmp.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cmp::detail {

struct DerElement {
    std::uint8_t tagClass = 0;
    std::uint32_t tagNumber = 0;
    bool constructed = false;
    std::size_t begin = 0;
    std::size_t valueBegin = 0;
    std::size_t valueEnd = 0;
    std::size_t end = 0;

    bool isUniversal(std::uint32_t number) const noexcept {
        return tagClass == 0 && tagNumber == number;
    }
    bool isContext(std::uint32_t number) const noexcept {
        return tagClass == 2 && tagNumber == number;
    }
};

class DerReader {
public:
    DerReader(const ByteBuffer& data, std::size_t begin, std::size_t end);

    bool next(DerElement& element, Error& error);
    bool atEnd() const noexcept { return position_ >= end_; }
    std::size_t position() const noexcept { return position_; }

    DerReader childReader(const DerElement& element) const;
    ByteBuffer bytes(const DerElement& element) const;
    ByteBuffer valueBytes(const DerElement& element) const;

private:
    const ByteBuffer* data_;
    std::size_t position_;
    std::size_t end_;
};

bool parseWholeElement(const ByteBuffer& data, DerElement& element, Error& error);
bool parseChildren(const ByteBuffer& data, const DerElement& parent,
                   std::vector<DerElement>& children, Error& error);

bool expectUniversal(const DerElement& element, std::uint32_t tag,
                     bool constructed, Error& error, const char* what);
bool expectContext(const DerElement& element, std::uint32_t tag,
                   bool constructed, Error& error, const char* what);

bool parseInteger(const ByteBuffer& data, const DerElement& element,
                  std::int64_t& value, Error& error);
bool parseNonNegativeInteger(const ByteBuffer& data, const DerElement& element,
                             std::uint64_t& value, Error& error);
bool parseBoolean(const ByteBuffer& data, const DerElement& element,
                  bool& value, Error& error);
bool parseNull(const ByteBuffer& data, const DerElement& element, Error& error);
bool parseOctetString(const ByteBuffer& data, const DerElement& element,
                      ByteBuffer& value, Error& error);
bool parseBitString(const ByteBuffer& data, const DerElement& element,
                    ByteBuffer& value, Error& error);
bool parseOid(const ByteBuffer& data, const DerElement& element,
              std::string& oid, Error& error);
bool parseGeneralizedTime(const ByteBuffer& data, const DerElement& element,
                          std::int64_t& epochSeconds, Error& error);

bool parseAlgorithmIdentifier(const ByteBuffer& data, const DerElement& element,
                              AlgorithmIdentifier& value, Error& error);

ByteBuffer toBytes(const ByteBuffer& data, const DerElement& element);

} // namespace cmp::detail

#endif
