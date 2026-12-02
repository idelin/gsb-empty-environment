#pragma once

#include <cstdint>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "cxl/hdm/hdm.h"

namespace hdmt {

using cxl::hdm::Byte;
using cxl::hdm::DecoderConfig;
using cxl::hdm::DecoderControlFields;
using cxl::hdm::HdmCapability;

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const std::string& name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

inline void fail(const std::string& msg, const char* file, int line) {
    throw std::runtime_error(std::string(file) + ":" + std::to_string(line) +
                             ": " + msg);
}

#define TEST_CASE(name)                                                    \
    static void name##_body();                                             \
    static ::hdmt::Registrar name##_reg(#name, &name##_body);             \
    static void name##_body()

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            ::hdmt::fail("CHECK failed: " #cond, __FILE__, __LINE__);     \
        }                                                                  \
    } while (0)

#define CHECK_EQ(a, b)                                                     \
    do {                                                                   \
        auto _va = (a);                                                    \
        auto _vb = (b);                                                    \
        if (!(_va == _vb)) {                                               \
            ::hdmt::fail("CHECK_EQ failed: " #a " == " #b, __FILE__,      \
                         __LINE__);                                        \
        }                                                                  \
    } while (0)

inline DecoderControlFields makeFields(std::uint8_t ig,
                                       std::uint8_t iw,
                                       bool committed,
                                       bool lock = false) {
    DecoderControlFields f;
    f.interleave_granularity = ig;
    f.interleave_ways = iw;
    f.committed = committed;
    f.commit = false;
    f.committing = false;
    f.lock_on_commit = lock;
    return f;
}

inline DecoderConfig makeDecoder(int index,
                                 std::uint64_t base,
                                 std::uint64_t size,
                                 DecoderControlFields fields,
                                 std::uint64_t target_list = 0) {
    DecoderConfig d;
    d.index = index;
    d.hpa_base = base;
    d.hpa_size = size;
    d.control = fields;
    d.raw_control = cxl::hdm::encodeControl(fields);
    d.target_list_low = target_list;
    return d;
}

inline DecoderConfig oneWayDecoder(int index,
                                   std::uint64_t base,
                                   std::uint64_t size,
                                   bool committed = true) {
    return makeDecoder(index, base, size, makeFields(0, 0, committed),
                       /*target_list=*/committed ? 0x1ULL : 0ULL);
}

inline std::vector<Byte> makeImage(const HdmCapability& cap) {
    return cxl::hdm::buildHdmImage(cap);
}

inline HdmCapability makeCapability(
    std::vector<DecoderConfig> decoders,
    std::uint8_t revision = 2,
    bool enable = true) {
    HdmCapability cap;
    cap.vendor_id = 0x1E98;  // example PCI Vendor ID
    cap.dvsec_id = cxl::hdm::HDM_DECODER_DVSEC_ID;
    cap.revision = revision;
    cap.decoder_enable = enable;
    cap.decoders = std::move(decoders);
    return cap;
}

}  // namespace hdmt
