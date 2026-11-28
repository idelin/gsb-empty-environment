// Test-only CPIO archive builder. Not installed with the library.
#ifndef CPIO_AUDIT_TEST_HELPERS_HPP
#define CPIO_AUDIT_TEST_HELPERS_HPP

#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace cpio_audit_test {

// S_IFMT bits, mirrored from the scanner so tests stay self contained.
constexpr std::uint32_t kFifo = 0010000;
constexpr std::uint32_t kChar = 0020000;
constexpr std::uint32_t kDir = 0040000;
constexpr std::uint32_t kBlock = 0060000;
constexpr std::uint32_t kReg = 0100000;
constexpr std::uint32_t kSymlink = 0120000;
constexpr std::uint32_t kSocket = 0140000;
constexpr std::uint32_t kSetUid = 04000;
constexpr std::uint32_t kSetGid = 02000;

struct EntrySpec {
    std::string name;
    std::uint32_t mode{0100644};
    std::string data;
    std::uint32_t ino{0};
    std::uint32_t nlink{1};
    std::uint32_t devmajor{0};
    std::uint32_t devminor{0};
    std::uint32_t rdevmajor{0};
    std::uint32_t rdevminor{0};
    std::uint32_t uid{0};
    std::uint32_t gid{0};
    std::uint32_t mtime{0};
    bool crc_format{false};
    // When >= 0, overrides the computed/canonical check field.
    long long check_override{-1};
};

inline std::string Hex8(std::uint32_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(8) << std::setfill('0') << value;
    return out.str();
}

inline std::size_t Align4(std::size_t value) {
    return (value + 3u) & ~static_cast<std::size_t>(3);
}

inline void AppendZeroPadding(std::string& blob, std::size_t used) {
    std::size_t padded = Align4(used);
    blob.append(padded - used, '\0');
}

inline std::uint32_t CrcSum(const std::string& data) {
    std::uint32_t sum = 0;
    for (char raw : data) {
        sum += static_cast<std::uint32_t>(static_cast<unsigned char>(raw));
    }
    return sum;
}

// Appends one CPIO entry (header + NUL-terminated name + padding + body +
// padding) to `blob` and returns the entry's starting offset.
inline std::size_t AppendEntry(std::string& blob, const EntrySpec& spec) {
    std::size_t entry_offset = blob.size();
    std::uint32_t namesize =
        static_cast<std::uint32_t>(spec.name.size()) + 1u;
    std::uint32_t filesize = static_cast<std::uint32_t>(spec.data.size());

    std::uint32_t check = 0;
    if (spec.crc_format) {
        check = CrcSum(spec.data);
    }
    if (spec.check_override >= 0) {
        check = static_cast<std::uint32_t>(spec.check_override);
    }

    std::ostringstream header;
    header << (spec.crc_format ? "070702" : "070701");
    header << Hex8(spec.ino);
    header << Hex8(spec.mode);
    header << Hex8(spec.uid);
    header << Hex8(spec.gid);
    header << Hex8(spec.nlink);
    header << Hex8(spec.mtime);
    header << Hex8(filesize);
    header << Hex8(spec.devmajor);
    header << Hex8(spec.devminor);
    header << Hex8(spec.rdevmajor);
    header << Hex8(spec.rdevminor);
    header << Hex8(namesize);
    header << Hex8(check);

    std::string header_text = header.str();
    blob.append(header_text);
    blob.append(spec.name);
    blob.push_back('\0');
    AppendZeroPadding(blob, 110u + static_cast<std::size_t>(namesize));
    blob.append(spec.data);
    AppendZeroPadding(blob, blob.size());
    return entry_offset;
}

// Appends the mandatory TRAILER!!! entry for one segment.
inline void AppendTrailer(std::string& blob, bool crc_format = false) {
    EntrySpec trailer;
    trailer.name = "TRAILER!!!";
    trailer.mode = 0;
    trailer.crc_format = crc_format;
    trailer.nlink = 1;
    AppendEntry(blob, trailer);
}

// A complete single-segment archive ending with TRAILER!!!.
inline std::string BuildArchive(const std::vector<EntrySpec>& entries,
                                bool crc_format = false) {
    std::string blob;
    for (EntrySpec spec : entries) {
        spec.crc_format = crc_format;
        AppendEntry(blob, spec);
    }
    AppendTrailer(blob, crc_format);
    return blob;
}

// Concatenates independently built segments with zero padding between them.
inline std::string ConcatSegments(const std::vector<std::string>& segments,
                                  std::size_t gap = 4) {
    std::string blob;
    for (const std::string& segment : segments) {
        blob.append(segment);
        blob.append(gap, '\0');
    }
    return blob;
}

}  // namespace cpio_audit_test

#endif  // CPIO_AUDIT_TEST_HELPERS_HPP
