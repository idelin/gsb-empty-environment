// Test-only little-endian EMF stream builder and canonical fixture helpers.
// Not part of the shipped library.
#pragma once

#include "emf_audit/emf_audit.hpp"

#include <cstdint>
#include <vector>

namespace emf_test {

class EmfStream {
public:
    void u8(std::uint8_t v) { body_.push_back(v); }
    void u16(std::uint16_t v) {
        body_.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        body_.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            body_.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
        }
    }
    void i16(std::int16_t v) { u16(static_cast<std::uint16_t>(v)); }
    void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
    void zeros(std::size_t n) { body_.insert(body_.end(), n, 0); }
    void append(const std::vector<std::uint8_t>& bytes) {
        body_.insert(body_.end(), bytes.begin(), bytes.end());
    }

    std::size_t size() const { return body_.size(); }
    std::vector<std::uint8_t>& mutable_body() { return body_; }
    const std::vector<std::uint8_t>& body() const { return body_; }

    void patch_u32(std::size_t off, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            body_[off + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
        }
    }

    // Start a normal record: writes Type and a Size placeholder.
    std::size_t begin(std::uint32_t type) {
        const std::size_t start = body_.size();
        u32(type);
        u32(0);
        ++record_count_;
        return start;
    }

    // Patch the record Size to the bytes emitted so far.
    void finish(std::size_t start) {
        patch_u32(start + 4, static_cast<std::uint32_t>(body_.size() - start));
    }

    // Emit a record whose declared Size is attacker-controlled and whose
    // payload bytes are exactly `payload` (actual length may differ).
    void raw_record(std::uint32_t type, std::uint32_t declared_size,
                    const std::vector<std::uint8_t>& payload) {
        u32(type);
        u32(declared_size);
        append(payload);
        ++record_count_;
    }

    // Prepend the canonical 88-byte EMR_HEADER and return the complete stream.
    // Zero overrides mean "compute from the body".
    std::vector<std::uint8_t> build(std::uint16_t n_handles,
                                    std::uint32_t n_bytes_override = 0,
                                    std::uint32_t n_records_override = 0) const {
        std::vector<std::uint8_t> out;
        out.reserve(88 + body_.size());
        auto put32 = [&](std::uint32_t v) {
            for (int i = 0; i < 4; ++i) {
                out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
            }
        };
        auto put16 = [&](std::uint16_t v) {
            out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        };

        const std::uint32_t n_bytes =
            n_bytes_override != 0 ? n_bytes_override
                                  : static_cast<std::uint32_t>(88 + body_.size());
        const std::uint32_t n_records =
            n_records_override != 0 ? n_records_override : record_count_ + 1;

        put32(emf_audit::emr::HEADER); // 0: Type
        put32(emf_audit::HEADER_MIN_SIZE); // 4: Size (88)
        // rclBounds @8
        put32(0); put32(0); put32(100); put32(100);
        // rclFrame @24 (0.01 mm units)
        put32(0); put32(0); put32(2540); put32(1900);
        put32(emf_audit::SIGNATURE_EMF); // 40: dSignature
        put32(emf_audit::VERSION_EMF);   // 44: nVersion
        put32(n_bytes);                  // 48: nBytes
        put32(n_records);                // 52: nRecords
        put16(n_handles);                // 56: nHandles
        put16(0);                        // 58: sReserved
        put32(0);                        // 60: nDescription
        put32(0);                        // 64: offDescription
        put32(0);                        // 68: nPalEntries
        put32(1024); put32(768);         // 72: szlDevice
        put32(254); put32(190);          // 80: szlMillimeters
        // Exactly 88 bytes.
        out.insert(out.end(), body_.begin(), body_.end());
        return out;
    }

    std::uint32_t record_count() const { return record_count_; }

private:
    std::vector<std::uint8_t> body_;
    std::uint32_t record_count_ = 0;
};

// -- Small record helpers ---------------------------------------------------

inline void add_eof(EmfStream& s, std::uint32_t size_last = 12) {
    const std::size_t start = s.begin(emf_audit::emr::EOF_RECORD);
    s.u32(size_last); // trailing nSizeLast (record is exactly 12 bytes)
    s.finish(start);
}

// Canonical [MS-EMF] EMR_EOF layout used by real producers: EMR(8) +
// nPalEntries(4) + offPalEntries(4) + SizeLast(4) = 20 bytes with no palette
// entries. SizeLast is the final field and equals the record Size (0x14).
inline void add_eof_canonical20(EmfStream& s) {
    const std::size_t start = s.begin(emf_audit::emr::EOF_RECORD);
    s.u32(0);  // nPalEntries
    s.u32(16); // offPalEntries -> points at the trailing SizeLast
    s.u32(20); // SizeLast == Size
    s.finish(start);
}

inline void add_select(EmfStream& s, std::uint32_t ih_object) {
    const std::size_t start = s.begin(emf_audit::emr::SELECTOBJECT);
    s.u32(ih_object);
    s.finish(start);
}

inline void add_delete(EmfStream& s, std::uint32_t ih_object) {
    const std::size_t start = s.begin(emf_audit::emr::DELETEOBJECT);
    s.u32(ih_object);
    s.finish(start);
}

inline void add_create_brush(EmfStream& s, std::uint32_t ih_brush,
                              std::uint32_t brush_style = 0 /*BS_SOLID*/,
                              std::uint32_t color_ref = 0x00FF0000u,
                              std::uint32_t hatch = 0) {
    const std::size_t start = s.begin(emf_audit::emr::CREATEBRUSHINDIRECT);
    s.u32(ih_brush);
    s.u32(brush_style);
    s.u32(color_ref);
    s.u32(hatch);
    s.finish(start); // 24 bytes
}

inline void add_create_pen(EmfStream& s, std::uint32_t ih_pen,
                           std::uint32_t pen_style = 0 /*PS_SOLID*/,
                           std::int32_t width_x = 1, std::int32_t width_y = 0,
                           std::uint32_t color_ref = 0x00000000u) {
    const std::size_t start = s.begin(emf_audit::emr::CREATEPEN);
    s.u32(ih_pen);
    s.u32(pen_style);
    s.i32(width_x);
    s.i32(width_y);
    s.u32(color_ref);
    s.finish(start); // 28 bytes
}

inline void add_set_bk_mode(EmfStream& s, std::uint32_t mode = 3 /*TRANSPARENT*/) {
    const std::size_t start = s.begin(0x00000012u /*EMR_SETBKMODE*/);
    s.u32(mode);
    s.finish(start); // 12 bytes
}

struct DibSpec {
    std::int32_t width = 4;
    std::int32_t height = 2; // positive => bottom-up
    std::uint16_t bit_count = 32;
    std::uint32_t compression = 0; // BI_RGB
    std::uint32_t cb_bmi = emf_audit::BITMAPINFOHEADER_SIZE;
    std::uint32_t cb_bits = 32;
    std::uint32_t off_bmi_override = 0; // 0 => default right after fixed prefix
    std::uint32_t off_bits_override = 0;
    std::uint32_t cb_bmi_override = 0;   // if nonzero overrides cb_bmi
    std::uint32_t cb_bits_override = 0;  // if nonzero overrides cb_bits
    std::uint32_t usage = 0;             // DIB_RGB_COLORS
};

inline std::vector<std::uint8_t> build_bitmap_info_header(const DibSpec& d) {
    std::vector<std::uint8_t> h(40, 0);
    auto put32 = [&](std::size_t off, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) h[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
    };
    auto put16 = [&](std::size_t off, std::uint16_t v) {
        h[off] = static_cast<std::uint8_t>(v & 0xFFu);
        h[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    };
    put32(0, 40);                 // biSize
    put32(4, static_cast<std::uint32_t>(d.width));
    put32(8, static_cast<std::uint32_t>(d.height));
    put16(12, 1);                 // biPlanes
    put16(14, d.bit_count);       // biBitCount
    put32(16, d.compression);     // biCompression
    put32(20, 0);                 // biSizeImage (0 valid for BI_RGB)
    put32(24, 0);                 // biXPelsPerMeter
    put32(28, 0);                 // biYPelsPerMeter
    put32(32, 0);                 // biClrUsed
    put32(36, 0);                 // biClrImportant
    return h;
}

inline void append_bmi(EmfStream& s, const DibSpec& d) {
    const std::uint32_t cb_bmi = d.cb_bmi_override != 0 ? d.cb_bmi_override : d.cb_bmi;
    const std::vector<std::uint8_t> header = build_bitmap_info_header(d);
    if (cb_bmi <= 40) {
        std::vector<std::uint8_t> part(header.begin(), header.begin() + cb_bmi);
        s.append(part);
    } else {
        s.append(header);
        s.zeros(cb_bmi - 40);
    }
}

// Append a well-formed EMR_STRETCHDIBITS (type 81) DIB record.
inline void add_stretch_dib(EmfStream& s, const DibSpec& d) {
    const std::uint32_t cb_bmi = d.cb_bmi_override != 0 ? d.cb_bmi_override : d.cb_bmi;
    const std::uint32_t cb_bits = d.cb_bits_override != 0 ? d.cb_bits_override : d.cb_bits;

    const std::size_t start = s.begin(emf_audit::emr::STRETCHDIBITS);
    s.zeros(16);                                  // rclBounds @8
    s.i32(0); s.i32(0);                           // xDest @24, yDest @28
    s.i32(0); s.i32(0);                           // xSrc @32, ySrc @36
    s.i32(d.width); s.i32(d.height);             // cxDest @40, cyDest @44
    s.u32(0x00CC0020u);                          // dwRop SRCCOPY @48
    s.i32(d.width); s.i32(d.height);             // cxSrc @52, cySrc @56

    const std::uint32_t off_bmi = d.off_bmi_override != 0 ? d.off_bmi_override : 80u;
    const std::uint32_t off_bits =
        d.off_bits_override != 0 ? d.off_bits_override : off_bmi + cb_bmi;
    s.u32(off_bmi);                               // offBmiSrc @60
    s.u32(cb_bmi);                                // cbBmiSrc @64
    s.u32(off_bits);                              // offBitsSrc @68
    s.u32(cb_bits);                               // cbBitsSrc @72
    s.u32(d.usage);                               // iUsageSrc @76 -> prefix ends @80

    append_bmi(s, d);                             // BMI at record offset 80
    s.zeros(cb_bits);                             // pixel bits
    s.finish(start);
}

// Append a well-formed EMR_SETDIBITSTODEVICE (type 80) DIB record.
inline void add_setdibits(EmfStream& s, const DibSpec& d) {
    const std::uint32_t cb_bmi = d.cb_bmi_override != 0 ? d.cb_bmi_override : d.cb_bmi;
    const std::uint32_t cb_bits = d.cb_bits_override != 0 ? d.cb_bits_override : d.cb_bits;

    const std::size_t start = s.begin(emf_audit::emr::SETDIBITSTODEVICE);
    s.zeros(16);                                  // rclBounds @8
    s.i32(0); s.i32(0);                           // xDest @24, yDest @28
    s.i32(0); s.i32(0);                           // xSrc @32, ySrc @36
    s.i32(d.width); s.i32(d.height);             // cxSrc @40, cySrc @44

    const std::uint32_t off_bmi = d.off_bmi_override != 0 ? d.off_bmi_override : 68u;
    const std::uint32_t off_bits =
        d.off_bits_override != 0 ? d.off_bits_override : off_bmi + cb_bmi;
    s.u32(off_bmi);                               // offBmiSrc @48
    s.u32(cb_bmi);                                // cbBmiSrc @52
    s.u32(off_bits);                              // offBitsSrc @56
    s.u32(cb_bits);                               // cbBitsSrc @60
    s.u32(d.usage);                               // iUsageSrc @64 -> prefix ends @68

    append_bmi(s, d);
    s.zeros(cb_bits);
    s.finish(start);
}

// Append an EMR_BITBLT (type 76) record carrying a source DIB.
inline void add_bitblt_dib(EmfStream& s, const DibSpec& d) {
    const std::uint32_t cb_bmi = d.cb_bmi_override != 0 ? d.cb_bmi_override : d.cb_bmi;
    const std::uint32_t cb_bits = d.cb_bits_override != 0 ? d.cb_bits_override : d.cb_bits;

    const std::size_t start = s.begin(emf_audit::emr::BITBLT);
    // After begin() the 8-byte EMR prefix is already emitted, so emit 72
    // payload bytes (rclBounds .. crBkColorSrc) to land iUsageSrc at @80.
    s.zeros(72);
    s.u32(d.usage); // iUsageSrc @80 -> next offset 84

    const std::uint32_t off_bmi = d.off_bmi_override != 0 ? d.off_bmi_override : 100u;
    const std::uint32_t off_bits =
        d.off_bits_override != 0 ? d.off_bits_override : off_bmi + cb_bmi;
    s.u32(off_bmi);   // offBmiSrc @84
    s.u32(cb_bmi);    // cbBmiSrc @88
    s.u32(off_bits);  // offBitsSrc @92
    s.u32(cb_bits);   // cbBitsSrc @96 -> prefix ends @100

    append_bmi(s, d);
    s.zeros(cb_bits);
    s.finish(start);
}

struct Point {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

inline void add_polypolygon(EmfStream& s, const std::vector<std::uint32_t>& counts,
                            const std::vector<Point>& points) {
    const std::size_t start = s.begin(emf_audit::emr::POLYPOLYGON);
    s.zeros(16);                              // rclBounds @8
    s.u32(static_cast<std::uint32_t>(counts.size())); // nPolygons @24
    s.u32(static_cast<std::uint32_t>(points.size()));  // cptTotal @28
    for (const Point& p : points) {
        s.i32(p.x);
        s.i32(p.y);
    }
    for (std::uint32_t c : counts) s.u32(c);
    s.finish(start);
}

inline void add_polypolygon16(EmfStream& s, const std::vector<std::uint32_t>& counts,
                              const std::vector<std::pair<std::int16_t, std::int16_t>>& points) {
    const std::size_t start = s.begin(emf_audit::emr::POLYPOLYGON16);
    s.zeros(16);
    s.u32(static_cast<std::uint32_t>(counts.size()));
    s.u32(static_cast<std::uint32_t>(points.size()));
    for (const auto& p : points) {
        s.i16(p.first);
        s.i16(p.second);
    }
    for (std::uint32_t c : counts) s.u32(c);
    s.finish(start);
}

} // namespace emf_test
