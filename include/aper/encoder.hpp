#ifndef APER_ENCODER_HPP
#define APER_ENCODER_HPP

#include "aper/aper.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aper {

struct EncoderOptions {
    uint32_t max_depth = 64;
    bool canonical_padding = true;
};

// Reference encoder for the schema model.  It produces BASIC-PER ALIGNED
// encodings and is primarily useful for tests, fuzzing and interoperability
// checks.  Integer values are limited to 64 bits.
class Encoder {
public:
    explicit Encoder(TypePtr root, EncoderOptions options = EncoderOptions());

    // Returns one complete encoding including the mandatory outer zero
    // padding.  Throws std::invalid_argument if the Value does not match the
    // schema.
    std::vector<uint8_t> encode(const Value& value) const;

private:
    TypePtr root_;
    EncoderOptions options_;
};

}  // namespace aper

#endif  // APER_ENCODER_HPP
