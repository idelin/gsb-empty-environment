// Test-only helper for synthesizing (and tampering) FITS byte streams.
// Header-only, standard library only. Shared by the unit tests and the
// fixture generator so CLI/CTest coverage exercises the same samples.

#pragma once

#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace fits_test {

inline std::string keywordField(const std::string& name) {
    assert(name.size() <= 8);
    std::string field(8, ' ');
    for (std::size_t i = 0; i < name.size(); ++i) {
        field[i] = name[i];
    }
    return field;
}

// Build a canonical 80-byte value card: KW...... = <value text> + spaces.
inline std::string makeCard(const std::string& name,
                            const std::string& valueText) {
    std::string card = keywordField(name) + "= " + valueText;
    assert(card.size() <= 80);
    card.append(80 - card.size(), ' ');
    return card;
}

inline std::string intCard(const std::string& name, long long value) {
    return makeCard(name, std::to_string(value));
}

inline std::string logicalCard(const std::string& name, bool value) {
    return makeCard(name, value ? "T" : "F");
}

inline std::string stringCard(const std::string& name,
                              const std::string& value) {
    return makeCard(name, "'" + value + "'");
}

inline std::string endCard() {
    return keywordField("END") + std::string(72, ' ');
}

inline std::string rawCard(const std::string& card80) {
    assert(card80.size() == 80);
    return card80;
}

inline void writeBe32(std::uint8_t* destination, std::uint32_t value) {
    destination[0] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    destination[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    destination[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    destination[3] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void writeBe64(std::uint8_t* destination, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        destination[i] =
            static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFF);
    }
}

class Builder {
public:
    void appendBytes(const std::uint8_t* bytes, std::size_t length) {
        output_.insert(output_.end(), bytes, bytes + length);
    }

    void appendBytes(const std::vector<std::uint8_t>& bytes) {
        appendBytes(bytes.data(), bytes.size());
    }

    void appendString(const std::string& text) {
        appendBytes(reinterpret_cast<const std::uint8_t*>(text.data()),
                    text.size());
    }

    void appendCard(const std::string& card) {
        assert(card.size() == 80);
        appendString(card);
    }

    // Append the END card and pad the header to a 2880-byte boundary with
    // spaces (FITS header padding convention).
    void endHeader() {
        appendCard(endCard());
        padToBlockSpaces();
    }

    void padToBlockSpaces() {
        while (output_.size() % 2880 != 0) {
            output_.push_back(static_cast<std::uint8_t>(' '));
        }
    }

    void padToBlockZeros() {
        while (output_.size() % 2880 != 0) {
            output_.push_back(0);
        }
    }

    // Append a data unit and zero-pad it to a 2880-byte block.
    void appendData(const std::vector<std::uint8_t>& data) {
        appendBytes(data);
        padToBlockZeros();
    }

    void truncateTail(std::size_t bytes) {
        if (bytes >= output_.size()) {
            output_.clear();
        } else {
            output_.resize(output_.size() - bytes);
        }
    }

    void resize(std::size_t size) { output_.resize(size); }

    std::size_t size() const { return output_.size(); }
    const std::vector<std::uint8_t>& bytes() const { return output_; }
    std::vector<std::uint8_t> take() { return std::move(output_); }

private:
    std::vector<std::uint8_t> output_;
};

// A minimal conformant Primary HDU: one 2880 header block plus one padded
// data block holding a single byte. Prefix standalone extension HDUs with
// this so synthesized attack files are complete FITS files.
inline std::vector<std::uint8_t> buildMinimalPrimary() {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", 1));
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>{0x7F});
    return builder.take();
}

inline std::vector<std::uint8_t> prependPrimary(
    const std::vector<std::uint8_t>& extensionHdu) {
    std::vector<std::uint8_t> file = buildMinimalPrimary();
    file.insert(file.end(), extensionHdu.begin(), extensionHdu.end());
    return file;
}

// Canonical BINTABLE payload used by the multi-HDU sample:
//   TFORM1 = '1J'  -> 4 bytes/row at offset 0
//   TFORM2 = 'PJ'  -> 8-byte P descriptor at offset 4
//   TFORM3 = 'QD'  -> 16-byte Q descriptor at offset 12
//   NAXIS1 = 28, NAXIS2 = 2, PCOUNT = 64
// `tamper` optionally rewrites one descriptor field for attack fixtures.
struct BintableTamper {
    bool overrideRow0POffset = false;
    std::uint32_t row0POffset = 0;
    bool overrideRow0PCount = false;
    std::uint32_t row0PCount = 3;
    bool overrideRow0QOffset = false;
    std::uint64_t row0QOffset = 16;
    bool overrideRow0QCount = false;
    std::uint64_t row0QCount = 2;
    bool setTheap = false;
    std::int64_t theap = 0;
    std::int64_t pcount = 64;
    bool includeTheapCard = false;
};

inline std::vector<std::uint8_t> buildBintableHdu(
    const BintableTamper& tamper = BintableTamper{}) {
    Builder builder;
    builder.appendCard(stringCard("XTENSION", "BINTABLE"));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 28));
    builder.appendCard(intCard("NAXIS2", 2));
    builder.appendCard(intCard("PCOUNT", tamper.pcount));
    builder.appendCard(intCard("GCOUNT", 1));
    if (tamper.includeTheapCard) {
        builder.appendCard(intCard("THEAP", tamper.theap));
    }
    builder.appendCard(intCard("TFIELDS", 3));
    builder.appendCard(stringCard("TTYPE1", "fixed_i32"));
    builder.appendCard(stringCard("TFORM1", "1J"));
    builder.appendCard(stringCard("TTYPE2", "var_i32_p"));
    builder.appendCard(stringCard("TFORM2", "PJ"));
    builder.appendCard(stringCard("TTYPE3", "var_f64_q"));
    builder.appendCard(stringCard("TFORM3", "QD"));
    builder.endHeader();

    std::vector<std::uint8_t> data(56 + static_cast<std::size_t>(tamper.pcount),
                                  0);

    // Row 0, fixed column at offset 0.
    writeBe32(data.data() + 0, 100);
    // Row 0, P descriptor at offset 4: count then offset.
    writeBe32(data.data() + 4,
              tamper.overrideRow0PCount ? tamper.row0PCount : 3u);
    writeBe32(data.data() + 8,
              tamper.overrideRow0POffset ? tamper.row0POffset : 0u);
    // Row 0, Q descriptor at offset 12: count then offset.
    writeBe64(data.data() + 12,
              tamper.overrideRow0QCount ? tamper.row0QCount : 2ull);
    writeBe64(data.data() + 20,
              tamper.overrideRow0QOffset ? tamper.row0QOffset : 16ull);

    // Row 1 starts at byte 28.
    writeBe32(data.data() + 28, 200);
    // Row 1, P descriptor at 28 + 4 = 32.
    writeBe32(data.data() + 32, 1);
    writeBe32(data.data() + 36, 32);
    // Row 1, Q descriptor at 28 + 12 = 40.
    writeBe64(data.data() + 40, 1);
    writeBe64(data.data() + 48, 40);

    // Heap payload (heap starts at data offset 56 when THEAP is absent).
    if (tamper.pcount >= 12) {
        writeBe32(data.data() + 56 + 0, 1);
        writeBe32(data.data() + 56 + 4, 2);
        writeBe32(data.data() + 56 + 8, 3);
    }
    if (tamper.pcount >= 32) {
        writeBe64(data.data() + 56 + 16, 0x4000000000000000ULL); // 2.0
        writeBe64(data.data() + 56 + 24, 0x4008000000000000ULL); // 3.0
    }
    if (tamper.pcount >= 36) {
        writeBe32(data.data() + 56 + 32, 7);
    }
    if (tamper.pcount >= 48) {
        writeBe64(data.data() + 56 + 40, 0x3FF8000000000000ULL); // 1.5
    }

    builder.appendData(data);
    return builder.take();
}

// Legal multi-HDU sample: Primary IMAGE + IMAGE extension + ASCII TABLE +
// BINTABLE with valid P/Q heap descriptors.
inline std::vector<std::uint8_t> buildValidMulti() {
    Builder builder;

    // HDU 0: primary, 8 bytes of 8-bit data.
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", 8));
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8});

    // HDU 1: IMAGE extension, 2x2 32-bit pixels (16 bytes).
    builder.appendCard(stringCard("XTENSION", "IMAGE"));
    builder.appendCard(intCard("BITPIX", 32));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 2));
    builder.appendCard(intCard("NAXIS2", 2));
    builder.endHeader();
    std::vector<std::uint8_t> imageData(16, 0);
    writeBe32(imageData.data() + 0, 10);
    writeBe32(imageData.data() + 4, 20);
    writeBe32(imageData.data() + 8, 30);
    writeBe32(imageData.data() + 12, 40);
    builder.appendData(imageData);

    // HDU 2: ASCII TABLE extension, two 24-byte rows.
    builder.appendCard(stringCard("XTENSION", "TABLE"));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 24));
    builder.appendCard(intCard("NAXIS2", 2));
    builder.appendCard(intCard("TFIELDS", 2));
    builder.appendCard(stringCard("TFORM1", "A12"));
    builder.appendCard(stringCard("TFORM2", "I6"));
    builder.endHeader();
    std::vector<std::uint8_t> asciiData(48, ' ');
    std::memcpy(asciiData.data() + 0, "hello       ", 12);
    std::memcpy(asciiData.data() + 12, "    42", 6);
    std::memcpy(asciiData.data() + 24, "world       ", 12);
    std::memcpy(asciiData.data() + 36, "    7", 6);
    builder.appendData(asciiData);

    // HDU 3: BINTABLE with heap (built by the shared helper). The helper
    // returns a standalone file; append its HDU bytes directly by stripping
    // nothing: buildBintableHdu returns exactly one complete HDU sequence.
    std::vector<std::uint8_t> bintable = buildBintableHdu();
    builder.appendBytes(bintable);

    return builder.take();
}

// Attack fixtures used by the CLI/CTest smoke checks.
inline std::vector<std::uint8_t> buildOverflowFixture() {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 4294967296LL)); // 2^32
    builder.appendCard(intCard("NAXIS2", 4294967296LL)); // 2^32 -> 2^64 wrap
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>{});
    return builder.take();
}

inline std::vector<std::uint8_t> buildDuplicateFixture() {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("BITPIX", 16)); // duplicate conflict
    builder.appendCard(intCard("NAXIS", 0));
    builder.endHeader();
    return builder.take();
}

inline std::vector<std::uint8_t> buildTruncatedFixture() {
    std::vector<std::uint8_t> file = buildValidMulti();
    Builder builder;
    builder.appendBytes(file);
    builder.truncateTail(300);
    return builder.take();
}

inline std::vector<std::uint8_t> buildHeapOobFixture() {
    BintableTamper tamper;
    tamper.overrideRow0POffset = true;
    tamper.row0POffset = 9999; // far beyond PCOUNT=64
    return prependPrimary(buildBintableHdu(tamper));
}

} // namespace fits_test
