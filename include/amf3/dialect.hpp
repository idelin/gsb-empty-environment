#pragma once

namespace amf3 {

// Wire marker dialects understood by the parser.
//
// Dialect::Streaming is the convention used by the RTMP/streaming middleware
// ecosystem (librtmp/RTMPDump, Wowza, Zend_Amf, goamf, Monibuca, and the
// marker table quoted by the Cisco Talos AMF3 advisories): Boolean false/true
// are two standalone markers (0x02/0x03), Integer is 0x04 and Dictionary is
// 0x11.  The Object header is a three-way U29 packing that distinguishes an
// object reference, a traits reference and inline traits.  This is the
// dialect implied by the task contract ("markers 0x00 Undefined .. 0x11
// Dictionary" plus an independent Traits reference table).
//
// Dialect::AdobeClassic is the table implemented by PyAMF / Apache Flex /
// Wireshark: Boolean is marker 0x02 followed by one value byte, Integer is
// 0x03 and Dictionary is 0x10; the Object header uses the compact one-bit
// inline/reference packing.
//
// Dialect::Auto retries a full parse with Streaming and then AdobeClassic;
// every attempt enforces the same security budgets.
enum class Dialect {
    Streaming = 0,
    AdobeClassic = 1,
    Auto = 2,
};

// The Streaming dialect packs the Object U29 header as:
//   bit 0 == 0            -> object reference, index = header >> 1
//   bit 0 == 1, bit 1 == 0 -> traits reference,  index = header >> 2
//   bits 0..1 == 11       -> inline traits:
//                             bit 2 externalizable, bit 3 dynamic,
//                             sealed member count = header >> 4
// The AdobeClassic dialect packs it as:
//   bit 0 == 0 -> object reference, index = header >> 1
//   bit 0 == 1 -> inline traits: bit 1 externalizable, bit 2 dynamic,
//                 sealed member count = header >> 3
inline bool usesTwoBitObjectHeader(Dialect dialect) noexcept {
    return dialect == Dialect::Streaming;
}

}  // namespace amf3
