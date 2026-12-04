#include "vhdx_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

#include "vhdx_audit/crc32c.hpp"

namespace vhdx_audit::detail {

void validateFileMagic(const Image& image, AuditReport& report) {
    if (image.size() < 8) {
        addFinding(report, Code::FileTruncated, Severity::Critical,
                   "image is smaller than the 8-byte VHDX file identifier",
                   kFileIdentifierOffset, "file@0x0");
        return;
    }
    const std::uint8_t* magic = image.at(kFileIdentifierOffset, 8);
    if (magic == nullptr || std::memcmp(magic, "vhdxfile", 8) != 0) {
        report.fileMagicOk = false;
        addFinding(report, Code::FileMagicBad, Severity::Critical,
                   "expected 8-byte magic \"vhdxfile\" at offset 0x0",
                   kFileIdentifierOffset, "file@0x0");
        return;
    }
    report.fileMagicOk = true;
}

namespace {

// Computes the VHDX checksum of a fixed-size structure block: the Checksum
// field (first u32 after the 4-byte signature, at block offset 4) is zeroed
// while the CRC-32C over the whole block is evaluated.
std::uint32_t computeBlockChecksum(const Image& image, std::uint64_t blockOffset,
                                  std::size_t blockSize) {
    std::vector<std::uint8_t> block(blockSize);
    const std::uint8_t* source = image.at(blockOffset, blockSize);
    if (source == nullptr) return 0;
    std::memcpy(block.data(), source, blockSize);
    block[kHdrChecksum + 0] = 0;
    block[kHdrChecksum + 1] = 0;
    block[kHdrChecksum + 2] = 0;
    block[kHdrChecksum + 3] = 0;
    return crc32c(block.data(), block.size());
}

void validateActiveHeaderSemantics(const HeaderView& header, const Image& image,
                                   AuditReport& report) {
    const std::string target = "activeHeader@0x" +
        [](std::uint64_t value) {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%llx",
                          static_cast<unsigned long long>(value));
            return std::string(buffer);
        }(header.fileOffset);

    if (header.version != 1) {
        addFinding(report, Code::HeaderVersionUnsupported, Severity::Error,
                   "Header Version must be 1, got " + std::to_string(header.version),
                   header.fileOffset + kHdrVersion, target);
    }
    if (header.logVersion != 0) {
        addFinding(report, Code::HeaderLogVersionInvalid, Severity::Error,
                   "Header LogVersion must be 0, got " +
                       std::to_string(header.logVersion),
                   header.fileOffset + kHdrLogVersion, target);
    }
    if (header.logOffset % kMiB != 0) {
        addFinding(report, Code::HeaderLogAlignmentInvalid, Severity::Error,
                   "LogOffset 0x" +
                       [](std::uint64_t v) {
                           char b[32];
                           std::snprintf(b, sizeof(b), "%llx",
                                         static_cast<unsigned long long>(v));
                           return std::string(b);
                       }(header.logOffset) +
                       " is not 1 MiB aligned",
                   header.fileOffset + kHdrLogOffset, target);
    }
    if (header.logLength % kMiB != 0) {
        addFinding(report, Code::HeaderLogAlignmentInvalid, Severity::Error,
                   "LogLength " + std::to_string(header.logLength) +
                       " is not a multiple of 1 MiB",
                   header.fileOffset + kHdrLogLength, target);
    }

    // A non-zero LogGuid announces an active log; the log extent it describes
    // must be a well-formed, in-file region outside the 1 MiB header section.
    if (!header.logGuid.isZero()) {
        const bool overflow = header.logOffset >
                              (std::numeric_limits<std::uint64_t>::max)() -
                                  static_cast<std::uint64_t>(header.logLength);
        if (overflow) {
            addFinding(report, Code::HeaderLogOverflow, Severity::Critical,
                       "LogOffset + LogLength overflows 64 bits for LogGuid " +
                           header.logGuid.toString(),
                       header.fileOffset + kHdrLogOffset, target);
            return;
        }
        const std::uint64_t logEnd =
            header.logOffset + static_cast<std::uint64_t>(header.logLength);
        if (logEnd > image.size()) {
            addFinding(report, Code::HeaderLogOutOfBounds, Severity::Error,
                       "log region [0x" +
                           [](std::uint64_t v) {
                               char b[32];
                               std::snprintf(b, sizeof(b), "%llx",
                                             static_cast<unsigned long long>(v));
                               return std::string(b);
                           }(header.logOffset) + ",0x" +
                           [](std::uint64_t v) {
                               char b[32];
                               std::snprintf(b, sizeof(b), "%llx",
                                             static_cast<unsigned long long>(v));
                               return std::string(b);
                           }(logEnd) +
                           ") exceeds file size " + std::to_string(image.size()),
                       header.fileOffset + kHdrLogOffset, target);
        }
        if (intervalsOverlap(header.logOffset, header.logLength, 0,
                             kHeaderSectionSize)) {
            addFinding(report, Code::HeaderLogInvadesHeaderArea, Severity::Error,
                       "log region overlaps the first 1 MiB header section "
                       "(file identifier, headers and region tables)",
                       header.logOffset, target);
        }
    }
}

}  // namespace

void validateHeaders(const Image& image, AuditReport& report) {
    const std::uint64_t offsets[2] = {kHeader1Offset, kHeader2Offset};

    for (std::size_t copy = 0; copy < 2; ++copy) {
        const std::uint64_t offset = offsets[copy];
        HeaderView header;
        header.copyIndex = copy;
        header.fileOffset = offset;

        if (!image.hasRange(offset, kHeaderBlockSize)) {
            header.present = false;
            addFinding(report, Code::FileTruncated, Severity::Critical,
                        "Header copy at 0x" +
                            [](std::uint64_t v) {
                                char b[32];
                                std::snprintf(b, sizeof(b), "%llx",
                                              static_cast<unsigned long long>(v));
                                return std::string(b);
                            }(offset) +
                            " is not fully present in the image",
                        offset, "header[" + std::to_string(copy) + "]");
            report.headers.push_back(header);
            continue;
        }

        header.present = true;
        const std::uint8_t* sig = image.at(offset + kHdrSig, 4);
        header.magicOk = sig != nullptr && std::memcmp(sig, "head", 4) == 0;
        if (!header.magicOk) {
            addFinding(report, Code::HeaderMagicBad, Severity::Error,
                        "Header signature must be \"head\" (0x68656164)",
                        offset + kHdrSig,
                        "header[" + std::to_string(copy) + "]@0x" +
                            std::to_string(offset));
        }

        header.storedChecksum = image.u32(offset + kHdrChecksum).value_or(0);
        header.computedChecksum =
            computeBlockChecksum(image, offset, kHeaderBlockSize);
        header.checksumOk = header.computedChecksum == header.storedChecksum;
        if (header.magicOk && !header.checksumOk) {
            addFinding(report, Code::HeaderChecksumMismatch, Severity::Error,
                        "Header CRC-32C mismatch: stored 0x" +
                            [](std::uint32_t v) {
                                char b[16];
                                std::snprintf(b, sizeof(b), "%08x", v);
                                return std::string(b);
                            }(header.storedChecksum) +
                            " computed 0x" +
                            [](std::uint32_t v) {
                                char b[16];
                                std::snprintf(b, sizeof(b), "%08x", v);
                                return std::string(b);
                            }(header.computedChecksum),
                        offset + kHdrChecksum,
                        "header[" + std::to_string(copy) + "]");
        }

        header.sequenceNumber = image.u64(offset + kHdrSequence).value_or(0);
        header.fileWriteGuid = image.guidAt(offset + kHdrFileWriteGuid);
        header.dataWriteGuid = image.guidAt(offset + kHdrDataWriteGuid);
        header.logGuid = image.guidAt(offset + kHdrLogGuid);
        header.logVersion = static_cast<std::uint16_t>(
            image.u16(offset + kHdrLogVersion).value_or(0));
        header.version = static_cast<std::uint16_t>(
            image.u16(offset + kHdrVersion).value_or(0));
        header.logLength = image.u32(offset + kHdrLogLength).value_or(0);
        header.logOffset = image.u64(offset + kHdrLogOffset).value_or(0);

        report.headers.push_back(header);
    }

    std::vector<std::size_t> valid;
    for (std::size_t i = 0; i < report.headers.size(); ++i) {
        if (report.headers[i].crcValidForSelection()) valid.push_back(i);
    }

    if (valid.empty()) {
        report.activeHeader = -1;
        addFinding(report, Code::HeaderNoValidActive, Severity::Critical,
                   "neither Header copy has a valid \"head\" signature and "
                   "CRC-32C; no active header can be elected",
                   kHeader1Offset, "headers");
        return;
    }

    std::size_t active = valid.front();
    for (std::size_t candidate : valid) {
        if (report.headers[candidate].sequenceNumber >
            report.headers[active].sequenceNumber) {
            active = candidate;
        }
    }

    // Equal SequenceNumber on both valid copies is only legal when the two
    // views are byte-identical. Divergent content is the dual-header fork
    // attack that must be refused rather than silently picking a view.
    for (std::size_t candidate : valid) {
        if (candidate == active) continue;
        if (report.headers[candidate].sequenceNumber !=
            report.headers[active].sequenceNumber) {
            continue;
        }
        const HeaderView& a = report.headers[active];
        const HeaderView& b = report.headers[candidate];
        const std::uint8_t* pa = image.at(a.fileOffset, kHeaderBlockSize);
        const std::uint8_t* pb = image.at(b.fileOffset, kHeaderBlockSize);
        if (pa != nullptr && pb != nullptr &&
            std::memcmp(pa, pb, kHeaderBlockSize) != 0) {
            addFinding(report, Code::HeaderSequenceFork, Severity::Critical,
                       "two CRC-valid Headers share SequenceNumber " +
                           std::to_string(a.sequenceNumber) +
                           " but their 4 KiB contents diverge "
                           "(dual-header view fork)",
                       a.fileOffset,
                       "header[0]@0x10000 vs header[1]@0x20000");
            active = std::min(a.copyIndex, b.copyIndex);
        }
    }

    report.activeHeader = static_cast<int>(active);
    validateActiveHeaderSemantics(report.headers[active], image, report);
}

}  // namespace vhdx_audit::detail
