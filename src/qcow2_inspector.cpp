#include "qcow2_inspector.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace qcow2 {

namespace {

constexpr uint32_t kQcowMagic = 0x514649fbU;  // "QFI\xfb"
constexpr uint64_t kL1OffsetMask = 0x00fffffffffffe00ULL;
constexpr uint64_t kFlagCopied = 1ULL << 63;
constexpr uint64_t kFlagCompressed = 1ULL << 62;
constexpr uint64_t kFlagZero = 1ULL << 61;
constexpr uint64_t kCompressedPayloadMask = 0x3fffffffffffffffULL;

constexpr uint32_t kExtEnd = 0x00000000U;
constexpr uint32_t kExtBackingFormat = 0xE2792ACAU;
constexpr uint32_t kExtFeatureTable = 0x6803f857U;
constexpr uint32_t kExtCryptoHeader = 0x0537be77U;
constexpr uint32_t kExtBitmaps = 0x23852875U;
constexpr uint32_t kExtDataFile = 0x44415441U;
constexpr uint32_t kExtCompressionAlgorithm = 0xc0318300U;
constexpr uint32_t kExtZonedFormat = 0x007a6264U;

constexpr uint64_t kV2HeaderSize = 72;
constexpr uint64_t kV3FixedHeaderSize = 104;

uint32_t loadBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t loadBe64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | p[i];
    }
    return value;
}

uint64_t loadBeInt(const uint8_t* p, unsigned bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        value = (value << 8) | p[i];
    }
    return value;
}

std::string hexU64(uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

std::string decU64(uint64_t value) {
    return std::to_string(value);
}

// Escapes arbitrary bytes for inclusion in a human-readable finding message.
std::string escapeBytes(const uint8_t* p, std::size_t n) {
    std::string out;
    out.reserve(n + 8);
    for (std::size_t i = 0; i < n; ++i) {
        unsigned char c = p[i];
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '"') {
            out += "\\\"";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c >= 0x20 && c < 0x7f) {
            out.push_back(static_cast<char>(c));
        } else {
            static const char kDigits[] = "0123456789abcdef";
            out += "\\x";
            out.push_back(kDigits[(c >> 4) & 0xF]);
            out.push_back(kDigits[c & 0xF]);
        }
    }
    return out;
}

std::string escapeString(const std::string& s) {
    return escapeBytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

uint64_t roundUpToMultiple(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

struct Region {
    uint64_t begin;
    uint64_t end;  // exclusive
    const char* label;
};

bool intervalsOverlap(uint64_t a_begin, uint64_t a_end, uint64_t b_begin, uint64_t b_end) {
    return a_begin < b_end && b_begin < a_end;
}

bool isKnownExtension(uint32_t type) {
    switch (type) {
        case kExtEnd:
        case kExtBackingFormat:
        case kExtFeatureTable:
        case kExtCryptoHeader:
        case kExtBitmaps:
        case kExtDataFile:
        case kExtCompressionAlgorithm:
        case kExtZonedFormat:
            return true;
        default:
            return false;
    }
}

// Returns human-readable risk reasons for a tenant-supplied backing file name.
std::vector<std::string> analyzeBackingPath(const std::string& path) {
    std::vector<std::string> reasons;

    if (path.find('\0') != std::string::npos) {
        reasons.emplace_back("embedded NUL byte inside declared length");
    }
    if (!path.empty() && path[0] == '/') {
        reasons.emplace_back("absolute host path");
    }
    if (path.size() >= 3 && path[1] == ':' &&
        (path[2] == '\\' || path[2] == '/') &&
        ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'))) {
        reasons.emplace_back("Windows drive-letter absolute path");
    }
    if (path.size() >= 2 && path[0] == '\\' && path[1] == '\\') {
        reasons.emplace_back("UNC path");
    }
    if (path.find("..") != std::string::npos) {
        reasons.emplace_back("parent-directory traversal sequence \"..\"");
    }

    // Generic URI scheme: scheme = ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ) ":"
    std::size_t colon = path.find(':');
    if (colon != std::string::npos && colon > 0) {
        bool valid_scheme = (path[0] >= 'A' && path[0] <= 'Z') ||
                            (path[0] >= 'a' && path[0] <= 'z');
        for (std::size_t i = 1; valid_scheme && i < colon; ++i) {
            char c = path[i];
            valid_scheme = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                           (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
        }
        if (valid_scheme) {
            reasons.push_back("protocol scheme \"" + path.substr(0, colon) + "\"");
        }
    }
    return reasons;
}

// Mutable analysis state for one inspection.
class Scanner {
public:
    Scanner(const Qcow2Policy& policy, const uint8_t* data, std::size_t size)
        : policy_(policy), data_(data), size_(size) {
        report_.block_severity = policy_.block_severity;
        report_.file_size = size_;
    }

    Qcow2Report run() {
        if (data_ == nullptr || size_ < 4) {
            add(Qcow2FindingCode::TruncatedImage, Qcow2Severity::Critical,
                "image is too small to contain the QCOW2 magic (need at least 4 bytes)");
            return std::move(report_);
        }

        const uint32_t magic = loadBe32(data_);
        if (magic != kQcowMagic) {
            add(Qcow2FindingCode::BadMagic, Qcow2Severity::Critical,
                "bad QCOW2 magic: expected 0x514649fb (\"QFI\\xfb\"), found " + hexU64(magic));
            return std::move(report_);
        }
        if (size_ < 8) {
            add(Qcow2FindingCode::HeaderTruncated, Qcow2Severity::Critical,
                "header is truncated before the version field (need at least 8 bytes)");
            return std::move(report_);
        }

        version_ = loadBe32(data_ + 4);
        report_.header.version = version_;
        if (version_ != 2 && version_ != 3) {
            add(Qcow2FindingCode::UnsupportedVersion, Qcow2Severity::Critical,
                "unsupported QCOW2 version " + decU64(version_) +
                "; only QCOW2 versions 2 and 3 are accepted");
            return std::move(report_);
        }
        if (size_ < kV2HeaderSize) {
            add(Qcow2FindingCode::HeaderTruncated, Qcow2Severity::Critical,
                "QCOW2 v" + decU64(version_) + " fixed header requires 72 bytes but only " +
                decU64(size_) + " bytes are present");
            return std::move(report_);
        }

        const uint64_t backing_offset = loadBe64(data_ + 8);
        const uint32_t backing_size = loadBe32(data_ + 16);
        cluster_bits_ = loadBe32(data_ + 20);
        const uint64_t virtual_size = loadBe64(data_ + 24);
        const uint32_t crypt_method = loadBe32(data_ + 32);
        l1_size_ = loadBe32(data_ + 36);
        l1_offset_ = loadBe64(data_ + 40);
        refcount_table_offset_ = loadBe64(data_ + 48);
        refcount_table_clusters_ = loadBe32(data_ + 56);

        Qcow2HeaderInfo& header = report_.header;
        header.backing_file_offset = backing_offset;
        header.backing_file_size = backing_size;
        header.cluster_bits = cluster_bits_;
        header.virtual_size = virtual_size;
        header.crypt_method = crypt_method;
        header.l1_size = l1_size_;
        header.l1_table_offset = l1_offset_;
        header.refcount_table_offset = refcount_table_offset_;
        header.refcount_table_clusters = refcount_table_clusters_;
        report_.parsed = true;

        checkBackingFile(backing_offset, backing_size);
        checkCryptMethod(crypt_method);
        checkClusterBits();

        if (version_ == 3 && size_ >= kV3FixedHeaderSize) {
            checkV3Fields(virtual_size);
        } else if (version_ == 3) {
            add(Qcow2FindingCode::HeaderTruncated, Qcow2Severity::High,
                "QCOW2 v3 header requires 104 bytes for the feature/refcount/header-length fields but only " +
                decU64(size_) + " bytes are present");
            refcount_order_ = 4;
            header.refcount_order = 4;
            header.header_length = kV3FixedHeaderSize;
        } else {
            // QCOW2 v2 has no refcount_order / header_length fields.
            refcount_order_ = 4;
            header.refcount_order = 4;
            header.header_length = kV2HeaderSize;
        }

        if (!geometry_ok_) {
            return std::move(report_);
        }

        buildMetadataRegions();
        true_refs_[0] += 1;  // Cluster 0 holds the QCOW2 header itself.
        accountL1TableRegion();

        if (version_ == 3 && policy_.parse_header_extensions) {
            uint64_t extension_limit = cluster_size_;
            if (l1_offset_ > 0 && l1_offset_ < extension_limit) {
                extension_limit = l1_offset_;
            }
            parseHeaderExtensions(extension_limit);
        }

        parseRefcountTable();
        walkL1Tables(virtual_size);

        if (policy_.audit_refcounts && refcount_order_ok_) {
            auditRefcounts();
        }

        return std::move(report_);
    }

private:
    const Qcow2Policy& policy_;
    const uint8_t* data_;
    std::size_t size_;
    Qcow2Report report_;

    uint32_t version_ = 0;
    uint32_t cluster_bits_ = 0;
    uint64_t cluster_size_ = 0;
    uint32_t refcount_order_ = 4;
    bool geometry_ok_ = false;
    bool refcount_order_ok_ = true;

    uint64_t l1_offset_ = 0;
    uint32_t l1_size_ = 0;
    uint64_t refcount_table_offset_ = 0;
    uint32_t refcount_table_clusters_ = 0;

    std::vector<Region> metadata_regions_;
    std::map<uint64_t, uint64_t> true_refs_;
    std::set<uint64_t> parsed_l2_offsets_;
    std::map<uint64_t, uint64_t> refcount_block_cache_;
    std::set<uint64_t> reported_ref_issues_;

    void add(Qcow2FindingCode code, Qcow2Severity severity, std::string message,
             uint64_t cluster_index = kQcow2NoCluster, uint64_t file_offset = 0,
             uint64_t expected = 0, uint64_t actual = 0) {
        if (report_.findings.size() >= policy_.max_findings) {
            report_.truncated_findings = true;
            return;
        }
        Qcow2Finding finding;
        finding.code = code;
        finding.severity = severity;
        finding.message = std::move(message);
        finding.cluster_index = cluster_index;
        finding.file_offset = file_offset;
        finding.expected = expected;
        finding.actual = actual;
        report_.findings.push_back(std::move(finding));
    }

    const Region* findRegionOverlap(uint64_t begin, uint64_t end) const {
        for (const Region& region : metadata_regions_) {
            if (intervalsOverlap(begin, end, region.begin, region.end)) {
                return &region;
            }
        }
        return nullptr;
    }

    void checkBackingFile(uint64_t offset, uint32_t size) {
        if (size == 0) {
            return;  // No backing file reference.
        }
        const uint64_t length = size;
        if (offset > size_ || length > static_cast<uint64_t>(size_) - offset) {
            add(Qcow2FindingCode::BackingFileOutOfBounds, Qcow2Severity::High,
                "backing_file descriptor out of bounds: offset=" + decU64(offset) +
                " size=" + decU64(length) + " but image file size is " + decU64(size_),
                kQcow2NoCluster, offset);
            return;
        }
        std::string path(reinterpret_cast<const char*>(data_ + offset),
                         static_cast<std::size_t>(length));
        report_.header.backing_file = path;

        const std::vector<std::string> reasons = analyzeBackingPath(path);
        if (!reasons.empty() || policy_.block_all_backing_files) {
            std::string message = "non-empty backing_file at offset " +
                                  decU64(offset) + " (" + decU64(length) + " bytes) = \"" +
                                  escapeString(path) + "\"";
            if (!reasons.empty()) {
                message += "; risk indicator(s): ";
                for (std::size_t i = 0; i < reasons.size(); ++i) {
                    if (i) message += "; ";
                    message += reasons[i];
                }
            } else {
                message += "; policy blocks every non-empty backing file in tenant-uploaded images";
            }
            add(Qcow2FindingCode::DangerousBackingFile, Qcow2Severity::Critical,
                std::move(message), kQcow2NoCluster, offset);
        }
    }

    void checkCryptMethod(uint32_t crypt_method) {
        if (crypt_method > 2) {
            add(Qcow2FindingCode::InvalidCryptMethod, Qcow2Severity::High,
                "crypt_method=" + decU64(crypt_method) +
                " is not a legal QCOW2 value (0=none, 1=AES-CBC, 2=LUKS)",
                kQcow2NoCluster, 32, 2, crypt_method);
        } else if (crypt_method != 0) {
            add(Qcow2FindingCode::EncryptionPresent, Qcow2Severity::Info,
                "image declares encryption (crypt_method=" + decU64(crypt_method) +
                "); metadata structures remain inspectable but guest data is opaque");
        }
    }

    void checkClusterBits() {
        if (cluster_bits_ < 9 || cluster_bits_ > 21) {
            add(Qcow2FindingCode::InvalidClusterBits, Qcow2Severity::High,
                "cluster_bits=" + decU64(cluster_bits_) +
                " is outside the allowed range [9, 21] (cluster size must be between 512 bytes and 2 MiB)",
                kQcow2NoCluster, 20, 21, cluster_bits_);
            return;
        }
        cluster_size_ = 1ULL << cluster_bits_;
        report_.header.cluster_size = cluster_size_;
        geometry_ok_ = true;
    }

    void checkV3Fields(uint64_t virtual_size) {
        const uint64_t incompatible = loadBe64(data_ + 72);
        refcount_order_ = loadBe32(data_ + 96);
        const uint32_t header_length = loadBe32(data_ + 100);

        Qcow2HeaderInfo& header = report_.header;
        header.incompatible_features = incompatible;
        header.refcount_order = refcount_order_;
        header.header_length = header_length;
        (void)virtual_size;  // used by L1 coverage check later.

        if (refcount_order_ > 6) {
            refcount_order_ok_ = false;
            add(Qcow2FindingCode::InvalidRefcountOrder, Qcow2Severity::High,
                "refcount_order=" + decU64(refcount_order_) +
                " exceeds the maximum supported value 6 (refcount entry width would be " +
                decU64(1ULL << refcount_order_) + " bits)",
                kQcow2NoCluster, 96, 6, refcount_order_);
        }

        bool length_valid = header_length >= kV3FixedHeaderSize &&
                            (header_length % 8 == 0);
        std::string length_reason;
        if (header_length < kV3FixedHeaderSize) {
            length_reason = "header_length " + decU64(header_length) + " is smaller than the fixed v3 header (104)";
        } else if (header_length % 8 != 0) {
            length_reason = "header_length " + decU64(header_length) + " is not 8-byte aligned";
        } else if (geometry_ok_ && header_length > cluster_size_) {
            length_valid = false;
            length_reason = "header_length " + decU64(header_length) +
                            " exceeds the first cluster size " + decU64(cluster_size_);
        }
        if (!length_valid) {
            add(Qcow2FindingCode::InvalidHeaderLength, Qcow2Severity::High,
                std::move(length_reason) + "; v3 requires header_length >= 104, 8-byte aligned and within cluster 0",
                kQcow2NoCluster, 100, kV3FixedHeaderSize, header_length);
        }

        if (policy_.check_unknown_features) {
            const uint64_t unknown = incompatible & ~policy_.known_incompatible_features;
            if (unknown != 0) {
                add(Qcow2FindingCode::UnknownIncompatibleFeature, Qcow2Severity::Critical,
                    "unknown incompatible_features bit(s) set: " + hexU64(unknown) +
                    " (configured known mask " + hexU64(policy_.known_incompatible_features) +
                    "); a conforming implementation must refuse such an image",
                    kQcow2NoCluster, 72);
            }
        }

        if ((incompatible & (1ULL << 1)) != 0) {
            add(Qcow2FindingCode::ImageMarkedCorrupt, Qcow2Severity::High,
                "incompatible_features CORRUPT bit (bit 1) is set: data structures may be corrupt and the image must not be passed to qemu-img or a block driver",
                kQcow2NoCluster, 72);
        }
        if ((incompatible & (1ULL << 0)) != 0) {
            add(Qcow2FindingCode::DirtyBitSet, Qcow2Severity::Info,
                "incompatible_features DIRTY bit (bit 0) is set: refcounts may be inconsistent; the cross-audit below still runs but results must be quarantined");
        }
        if ((incompatible & (1ULL << 2)) != 0) {
            add(Qcow2FindingCode::ExternalDataFileFeature, Qcow2Severity::High,
                "incompatible_features DATA_FILE bit (bit 2) is set: guest data may reside in an external data file that this in-image audit cannot cover");
        }
        if ((incompatible & (1ULL << 3)) != 0) {
            add(Qcow2FindingCode::CompressionFeature, Qcow2Severity::Info,
                "incompatible_features COMPRESSION bit (bit 3) is set: compressed L2 cluster descriptors are decoded with the cluster_bits packing");
        }
        if ((incompatible & (1ULL << 4)) != 0) {
            add(Qcow2FindingCode::ExtendedL2Unsupported, Qcow2Severity::High,
                "incompatible_features EXT_L2 bit (bit 4) is set: extended L2 entries use a wider layout than the classic 64-bit entries parsed here; fail-closed refusal");
        }
    }

    void buildMetadataRegions() {
        metadata_regions_.push_back({0, cluster_size_, "QCOW2 header cluster (cluster 0)"});

        const uint64_t l1_bytes = static_cast<uint64_t>(l1_size_) * 8ULL;
        const uint64_t l1_span = roundUpToMultiple(l1_bytes, cluster_size_);
        metadata_regions_.push_back({l1_offset_, l1_offset_ + l1_span, "L1 table region"});

        const uint64_t rt_span = static_cast<uint64_t>(refcount_table_clusters_) * cluster_size_;
        metadata_regions_.push_back({refcount_table_offset_,
                                     refcount_table_offset_ + rt_span,
                                     "refcount table region"});
    }

    void accountL1TableRegion() {
        const uint64_t l1_bytes = static_cast<uint64_t>(l1_size_) * 8ULL;
        const uint64_t l1_span = roundUpToMultiple(l1_bytes, cluster_size_);
        if (l1_offset_ + l1_span <= l1_offset_) {
            return;  // overflow guard (not reachable for uint32 l1_size)
        }
        const uint64_t first = l1_offset_ / cluster_size_;
        const uint64_t last_exclusive = (l1_offset_ + l1_span + cluster_size_ - 1) / cluster_size_;
        for (uint64_t cluster = first; cluster < last_exclusive; ++cluster) {
            true_refs_[cluster] += 1;
        }
    }

    void parseHeaderExtensions(uint64_t limit) {
        uint64_t position = kV3FixedHeaderSize;
        uint64_t iterations = 0;

        while (true) {
            if (++iterations > 1000000U) {
                add(Qcow2FindingCode::InternalError, Qcow2Severity::High,
                    "header extension traversal exceeded the iteration safety cap");
                break;
            }
            if (position + 8 > limit || position + 8 > size_) {
                add(Qcow2FindingCode::HeaderExtensionMissingEndMarker, Qcow2Severity::High,
                    "TLV extension stream at offset " + decU64(position) +
                    " has no room for an 8-byte type/length header before boundary " +
                    decU64(limit) + " (first cluster/L1 boundary) or EOF " + decU64(size_) +
                    "; the required 0x00000000 end marker is missing",
                    kQcow2NoCluster, position);
                break;
            }

            const uint32_t type = loadBe32(data_ + position);
            const uint32_t length32 = loadBe32(data_ + position + 4);
            const uint64_t data_position = position + 8;
            const uint64_t length = length32;
            const uint64_t padded_length = roundUpToMultiple(length, 8);
            const uint64_t total_extent = 8 + padded_length;

            Qcow2HeaderExtensionInfo info;
            info.type = type;
            info.length = length32;
            info.offset = position;
            if (data_position <= size_ &&
                length <= static_cast<uint64_t>(size_) - data_position) {
                info.data_preview = escapeBytes(data_ + data_position,
                                                 static_cast<std::size_t>(std::min<uint64_t>(length, 64)));
            }

            if (type == kExtEnd) {
                info.end_marker = true;
                report_.extensions.push_back(std::move(info));
                report_.end_marker_found = true;
                break;
            }
            report_.extensions.push_back(info);

            const bool length_overflows_file =
                data_position > size_ || length > static_cast<uint64_t>(size_) - data_position;
            const bool arithmetic_overflow =
                padded_length < length || total_extent < padded_length ||
                position + total_extent < position;

            if (length_overflows_file || arithmetic_overflow) {
                add(Qcow2FindingCode::HeaderExtensionLengthOverflow, Qcow2Severity::High,
                    "header extension type " + hexU64(type) + " at offset " + decU64(position) +
                    " declares length " + decU64(length) + " (padded " + decU64(padded_length) +
                    ") whose data extends beyond EOF or wraps TLV arithmetic; this is the classic "
                    "extension length integer-overflow parser attack",
                    kQcow2NoCluster, position + 4);
                break;
            }

            const uint64_t end_position = position + total_extent;
            if (end_position > limit) {
                add(Qcow2FindingCode::HeaderExtensionBoundaryViolation, Qcow2Severity::High,
                    "header extension type " + hexU64(type) + " at offset " + decU64(position) +
                    " (length " + decU64(length) + ", 8-byte padded " + decU64(padded_length) +
                    ") ends at offset " + decU64(end_position) + " and crosses the extension "
                    "boundary " + decU64(limit) + " (first cluster or l1_table_offset)",
                    kQcow2NoCluster, position);
                break;
            }

            if (type == kExtBackingFormat) {
                add(Qcow2FindingCode::BackingFormatExtension, Qcow2Severity::High,
                    "high-risk Backing File Format extension (type 0xE2792ACA) at offset " +
                    decU64(position) + " carries format descriptor \"" + info.data_preview +
                    "\"; a backing chain must not be opened by the admission pipeline",
                    kQcow2NoCluster, position);
            } else if (type == kExtCryptoHeader) {
                add(Qcow2FindingCode::EncryptionPresent, Qcow2Severity::Info,
                    "crypto header extension (type 0x0537be77) at offset " + decU64(position) +
                    " indicates an encrypted (LUKS) QCOW2 image");
            } else if (!isKnownExtension(type)) {
                add(Qcow2FindingCode::UnknownHeaderExtension, Qcow2Severity::Medium,
                    "unknown header extension type " + hexU64(type) + " at offset " +
                    decU64(position) + " (length " + decU64(length) +
                    "); this inspector does not recognize its TLV semantics",
                    kQcow2NoCluster, position);
            }

            position = end_position;
        }
    }

    void parseRefcountTable() {
        if (refcount_table_clusters_ == 0) {
            add(Qcow2FindingCode::RefcountTableInvalid, Qcow2Severity::High,
                "refcount_table_clusters is 0; no refcount table is present and the "
                "declared refcount audit cannot run",
                kQcow2NoCluster, 56);
            return;
        }
        if (refcount_table_offset_ % cluster_size_ != 0) {
            add(Qcow2FindingCode::RefcountTableInvalid, Qcow2Severity::High,
                "refcount_table_offset=" + hexU64(refcount_table_offset_) +
                " is not cluster-aligned to cluster size " + decU64(cluster_size_),
                refcount_table_offset_ / cluster_size_, 48);
        }

        const uint64_t rt_span =
            static_cast<uint64_t>(refcount_table_clusters_) * cluster_size_;
        if (refcount_table_offset_ > size_ ||
            rt_span > static_cast<uint64_t>(size_) - refcount_table_offset_) {
            add(Qcow2FindingCode::RefcountTableOutOfBounds, Qcow2Severity::High,
                "refcount table region [offset=" + decU64(refcount_table_offset_) +
                ", span=" + decU64(rt_span) + ") exceeds image file size " + decU64(size_),
                refcount_table_offset_ / cluster_size_, 48);
        }

        // The refcount table region itself is referenced by the header field.
        const uint64_t rt_first_cluster = refcount_table_offset_ / cluster_size_;
        for (uint64_t c = 0; c < refcount_table_clusters_; ++c) {
            true_refs_[rt_first_cluster + c] += 1;
        }

        const uint64_t slots_per_cluster = cluster_size_ / 8;  // 64-bit pointers
        const uint64_t rt_slots =
            static_cast<uint64_t>(refcount_table_clusters_) * slots_per_cluster;
        const uint64_t readable_slots =
            refcount_table_offset_ <= size_
                ? std::min<uint64_t>(rt_slots,
                                     (size_ - refcount_table_offset_) / 8)
                : 0;

        for (uint64_t slot = 0; slot < rt_slots; ++slot) {
            const uint64_t entry_offset = refcount_table_offset_ + slot * 8;
            if (slot >= readable_slots) {
                add(Qcow2FindingCode::RefcountTableEntryOutOfRange, Qcow2Severity::High,
                    "refcount table slot " + decU64(slot) + " at file offset " +
                    decU64(entry_offset) + " is outside the image file; table declares " +
                    decU64(rt_slots) + " slots",
                    kQcow2NoCluster, entry_offset);
                break;
            }

            const uint64_t block_offset = loadBe64(data_ + entry_offset);
            if (block_offset == 0) {
                continue;  // Unused refcount table slot.
            }

            const uint64_t block_cluster = block_offset / cluster_size_;
            if (block_offset % cluster_size_ != 0) {
                add(Qcow2FindingCode::RefcountTableEntryUnaligned, Qcow2Severity::High,
                    "refcount table slot " + decU64(slot) + " points to offset " +
                    hexU64(block_offset) + " which is not cluster-aligned",
                    block_cluster, entry_offset);
                continue;
            }

            const uint64_t block_end =
                (block_offset <= std::numeric_limits<uint64_t>::max() - cluster_size_)
                    ? block_offset + cluster_size_
                    : std::numeric_limits<uint64_t>::max();

            if (intervalsOverlap(block_offset, block_end,
                                refcount_table_offset_,
                                refcount_table_offset_ + rt_span)) {
                add(Qcow2FindingCode::RefcountSelfReference, Qcow2Severity::Critical,
                    "refcount table slot " + decU64(slot) + " points to refcount block "
                    "cluster " + decU64(block_cluster) + " at " + hexU64(block_offset) +
                    " which overlaps the refcount table itself (self-reference); the table "
                    "would be misinterpreted as a refcount block",
                    block_cluster, entry_offset);
                continue;
            }

            const Region* overlap = findRegionOverlap(block_offset, block_end);
            if (overlap != nullptr) {
                add(Qcow2FindingCode::RefcountBlockOverlapsMetadata, Qcow2Severity::High,
                    "refcount block for slot " + decU64(slot) + " at cluster " +
                    decU64(block_cluster) + " (" + hexU64(block_offset) + ") overlaps " +
                    overlap->label,
                    block_cluster, entry_offset);
            }

            if (block_offset > size_ ||
                cluster_size_ > static_cast<uint64_t>(size_) - block_offset) {
                add(Qcow2FindingCode::RefcountBlockOutOfBounds, Qcow2Severity::High,
                    "refcount block for slot " + decU64(slot) + " at cluster " +
                    decU64(block_cluster) + " (" + hexU64(block_offset) +
                    ") extends beyond EOF (" + decU64(size_) + ")",
                    block_cluster, entry_offset);
                continue;
            }

            metadata_regions_.push_back({block_offset, block_end,
                                         "refcount block"});
            refcount_block_cache_[slot] = block_offset;
            true_refs_[block_cluster] += 1;  // Refcount table -> block edge.
        }
    }

    void walkL1Tables(uint64_t virtual_size) {
        if (l1_offset_ == 0 || l1_offset_ < cluster_size_) {
            add(Qcow2FindingCode::L1OffsetInHeaderCluster, Qcow2Severity::High,
                "l1_table_offset=" + hexU64(l1_offset_) +
                " lies in cluster 0 (the QCOW2 header/extension cluster); the L1 table "
                "must be allocated outside the header cluster",
                l1_offset_ / cluster_size_, 40);
        } else if (l1_offset_ % cluster_size_ != 0) {
            add(Qcow2FindingCode::L1OffsetUnaligned, Qcow2Severity::High,
                "l1_table_offset=" + hexU64(l1_offset_) + " is not cluster-aligned to "
                "cluster size " + decU64(cluster_size_),
                l1_offset_ / cluster_size_, 40);
        }

        const uint64_t l1_bytes = static_cast<uint64_t>(l1_size_) * 8ULL;
        if (l1_offset_ > size_ || l1_bytes > static_cast<uint64_t>(size_) - l1_offset_) {
            add(Qcow2FindingCode::L1TableOutOfBounds, Qcow2Severity::High,
                "L1 table region [offset=" + decU64(l1_offset_) + ", entries=" +
                decU64(l1_size_) + "] extends beyond image file size " + decU64(size_),
                l1_offset_ / cluster_size_, 40);
            return;
        }

        // One L2 table (one cluster) contains cluster_size/8 entries, each
        // mapping one cluster, so one L1 entry covers cluster_size^2/8 bytes.
        const uint64_t bytes_per_l2 = cluster_size_ * (cluster_size_ / 8);
        const uint64_t required_l1 =
            virtual_size / bytes_per_l2 + (virtual_size % bytes_per_l2 != 0 ? 1 : 0);
        if (static_cast<uint64_t>(l1_size_) < required_l1) {
            add(Qcow2FindingCode::L1SizeTooSmall, Qcow2Severity::High,
                "l1_size=" + decU64(l1_size_) + " is insufficient for virtual_size=" +
                decU64(virtual_size) + ": at least " + decU64(required_l1) +
                " L1 entries are required (each L2 table covers " + decU64(bytes_per_l2) +
                " bytes)",
                kQcow2NoCluster, 36, required_l1, l1_size_);
        }

        for (uint64_t index = 0; index < l1_size_; ++index) {
            const uint64_t entry_offset = l1_offset_ + index * 8;
            const uint64_t entry = loadBe64(data_ + entry_offset);
            if (entry == 0) {
                continue;  // Unused L1 slot.
            }

            const uint64_t l2_offset = entry & kL1OffsetMask;
            const uint64_t allowed_bits = kL1OffsetMask | kFlagCopied;
            if ((entry & ~allowed_bits) != 0) {
                add(Qcow2FindingCode::L1EntryReservedBits, Qcow2Severity::High,
                    "L1 entry[" + decU64(index) + "] raw value " + hexU64(entry) +
                    " sets reserved bits outside the offset mask " + hexU64(kL1OffsetMask) +
                    " and copied bit 63",
                    index, entry_offset);
            }

            if (l2_offset % cluster_size_ != 0) {
                add(Qcow2FindingCode::L1EntryUnaligned, Qcow2Severity::High,
                    "L1 entry[" + decU64(index) + "] L2 table offset " + hexU64(l2_offset) +
                    " is not aligned to cluster size " + decU64(cluster_size_),
                    l2_offset / cluster_size_, entry_offset);
            }

            const uint64_t l2_cluster = l2_offset / cluster_size_;
            if (l2_offset == 0) {
                add(Qcow2FindingCode::L1TargetOverlapsMetadata, Qcow2Severity::Critical,
                    "L1 entry[" + decU64(index) + "] points to L2 table offset 0, i.e. the "
                    "QCOW2 header cluster; parsing the header as an L2 table would corrupt "
                    "mapping state",
                    0, entry_offset);
                continue;
            }
            if (l2_offset > size_ ||
                cluster_size_ > static_cast<uint64_t>(size_) - l2_offset) {
                add(Qcow2FindingCode::L2TableOutOfBounds, Qcow2Severity::High,
                    "L1 entry[" + decU64(index) + "] L2 table at cluster " +
                    decU64(l2_cluster) + " (" + hexU64(l2_offset) + ") extends beyond EOF " +
                    decU64(size_),
                    l2_cluster, entry_offset);
                continue;
            }

            const Region* overlap = findRegionOverlap(l2_offset, l2_offset + cluster_size_);
            if (overlap != nullptr) {
                add(Qcow2FindingCode::L1TargetOverlapsMetadata, Qcow2Severity::High,
                    "L1 entry[" + decU64(index) + "] points to L2 table cluster " +
                    decU64(l2_cluster) + " at " + hexU64(l2_offset) + " which overlaps " +
                    overlap->label + "; L2 tables must not alias header/L1/refcount metadata",
                    l2_cluster, entry_offset);
                continue;
            }

            const bool newly_seen_l2 = parsed_l2_offsets_.insert(l2_offset).second;
            if (!newly_seen_l2) {
                add(Qcow2FindingCode::DuplicateL2Table, Qcow2Severity::High,
                    "L1 entry[" + decU64(index) + "] points to L2 table cluster " +
                    decU64(l2_cluster) + " (" + hexU64(l2_offset) +
                    ") already referenced by an earlier L1 entry; two L1 slots alias the "
                    "same L2 table",
                    l2_cluster, entry_offset);
            }

            // Every L1 edge contributes one reference to its L2 table cluster.
            true_refs_[l2_cluster] += 1;
            if (newly_seen_l2) {
                parseL2Table(l2_offset, l2_cluster, static_cast<uint32_t>(index));
            }
        }
    }

    void parseL2Table(uint64_t l2_offset, uint64_t l2_cluster, uint32_t l1_index) {
        const uint64_t entries_per_table = cluster_size_ / 8;
        for (uint64_t index = 0; index < entries_per_table; ++index) {
            const uint64_t entry_offset = l2_offset + index * 8;
            const uint64_t entry = loadBe64(data_ + entry_offset);
            if (entry == 0) {
                continue;  // Unallocated L2 slot.
            }

            if ((entry & kFlagCompressed) != 0) {
                parseCompressedL2Entry(entry, l2_cluster, index, entry_offset, l1_index);
                continue;
            }

            const uint64_t host_offset = entry & kL1OffsetMask;
            const uint64_t allowed_bits = kL1OffsetMask | kFlagCopied | kFlagZero;
            if ((entry & ~allowed_bits) != 0) {
                add(Qcow2FindingCode::L2EntryReservedBits, Qcow2Severity::High,
                    "L2 entry[" + decU64(index) + "] in L2 cluster " + decU64(l2_cluster) +
                    " (L1 index " + decU64(l1_index) + ") raw value " + hexU64(entry) +
                    " sets reserved bits outside the offset mask and copied/zero flags",
                    l2_cluster, entry_offset);
            }

            if (host_offset % cluster_size_ != 0) {
                add(Qcow2FindingCode::L2ClusterUnaligned, Qcow2Severity::High,
                    "L2 entry[" + decU64(index) + "] in L2 cluster " + decU64(l2_cluster) +
                    " declares host cluster offset " + hexU64(host_offset) +
                    " which is not aligned to cluster size " + decU64(cluster_size_),
                    host_offset / cluster_size_, entry_offset);
                continue;
            }

            if (host_offset == 0) {
                if ((entry & kFlagZero) != 0) {
                    continue;  // Explicit zero cluster: no host allocation.
                }
                add(Qcow2FindingCode::L2EntryInvalid, Qcow2Severity::High,
                    "L2 entry[" + decU64(index) + "] in L2 cluster " + decU64(l2_cluster) +
                    " is non-zero but has a zero host offset without the ZERO flag",
                    l2_cluster, entry_offset);
                continue;
            }

            const uint64_t data_cluster = host_offset / cluster_size_;
            if (host_offset > size_ ||
                cluster_size_ > static_cast<uint64_t>(size_) - host_offset) {
                add(Qcow2FindingCode::DataClusterOutOfBounds, Qcow2Severity::High,
                    "L2 entry[" + decU64(index) + "] in L2 cluster " + decU64(l2_cluster) +
                    " maps to host data cluster " + decU64(data_cluster) + " at " +
                    hexU64(host_offset) + " which extends beyond EOF " + decU64(size_),
                    data_cluster, entry_offset);
                continue;
            }

            const Region* overlap =
                findRegionOverlap(host_offset, host_offset + cluster_size_);
            if (overlap != nullptr) {
                add(Qcow2FindingCode::DataClusterOverlapsMetadata, Qcow2Severity::High,
                    "L2 entry[" + decU64(index) + "] maps a guest cluster to host data "
                    "cluster " + decU64(data_cluster) + " at " + hexU64(host_offset) +
                    " which overlaps " + overlap->label + "; write-time COW would overwrite "
                    "metadata",
                    data_cluster, entry_offset);
            }

            // One L2 mapping edge -> one real reference to the host data cluster.
            true_refs_[data_cluster] += 1;
        }
    }

    void parseCompressedL2Entry(uint64_t entry, uint64_t l2_cluster, uint64_t index,
                                 uint64_t entry_offset, uint32_t l1_index) {
        // QCOW2 compressed descriptor (spec): x = 62 - (cluster_bits - 8).
        // Bits [0, x-1] hold the (usually unaligned) host byte offset;
        // bits [x, 61] hold the number of ADDITIONAL 512-byte sectors beyond
        // the sector containing the offset.
        const uint32_t size_field_bits = cluster_bits_ - 8;  // 1..13 for cb in [9,21]
        const uint32_t offset_field_bits = 62 - size_field_bits;
        const uint64_t payload = entry & kCompressedPayloadMask;
        const uint64_t extra_sectors = payload >> offset_field_bits;
        const uint64_t offset_mask = (1ULL << offset_field_bits) - 1;
        const uint64_t host_offset = payload & offset_mask;
        const uint64_t total_sectors = extra_sectors + 1;
        const uint64_t span_bytes = total_sectors * 512ULL;
        const uint64_t range_end = host_offset + span_bytes;  // < 2^62 for valid fields

        if (offset_field_bits > 56 && (host_offset & ~((1ULL << 56) - 1)) != 0) {
            add(Qcow2FindingCode::CompressedDescriptorReservedBits, Qcow2Severity::Medium,
                "compressed L2 entry[" + decU64(index) + "] in L2 cluster " +
                decU64(l2_cluster) + " uses cluster_bits=" + decU64(cluster_bits_) +
                " whose offset field reaches bits above 55; spec requires those upper bits "
                "to be zero (host offset=" + hexU64(host_offset) + ")",
                l2_cluster, entry_offset);
        }

        if (host_offset >= size_ || range_end > size_ || range_end < host_offset) {
            add(Qcow2FindingCode::CompressedClusterOutOfBounds, Qcow2Severity::High,
                "compressed L2 entry[" + decU64(index) + "] in L2 cluster " +
                decU64(l2_cluster) + " (L1 index " + decU64(l1_index) +
                ") decodes to host offset " + hexU64(host_offset) + ", extra sectors=" +
                decU64(extra_sectors) + " (total " + decU64(total_sectors) +
                " sectors / " + decU64(span_bytes) + " bytes), compressed range end " +
                decU64(range_end) + " beyond file size " + decU64(size_),
                l2_cluster, entry_offset);
        }

        // Reference audit accounts for the named starting host cluster.
        true_refs_[host_offset / cluster_size_] += 1;
    }

    bool resolveRefcountBlock(uint64_t block_slot, uint64_t& block_offset) {
        auto cached = refcount_block_cache_.find(block_slot);
        if (cached != refcount_block_cache_.end()) {
            block_offset = cached->second;
            return block_offset != 0;
        }

        const uint64_t entry_offset = refcount_table_offset_ + block_slot * 8;
        if (entry_offset + 8 > size_) {
            if (reported_ref_issues_.insert(block_slot).second) {
                add(Qcow2FindingCode::RefcountTableEntryOutOfRange, Qcow2Severity::High,
                    "refcount block slot " + decU64(block_slot) + " at offset " +
                    decU64(entry_offset) + " is outside the image file",
                    kQcow2NoCluster, entry_offset);
            }
            return false;
        }

        const uint64_t pointer = loadBe64(data_ + entry_offset);
        if (pointer == 0) {
            if (reported_ref_issues_.insert(block_slot).second) {
                add(Qcow2FindingCode::RefcountBlockMissing, Qcow2Severity::High,
                    "refcount table slot " + decU64(block_slot) +
                    " is empty (no refcount block) but clusters in its range are audited",
                    kQcow2NoCluster, entry_offset);
            }
            refcount_block_cache_[block_slot] = 0;
            return false;
        }
        if (pointer % cluster_size_ != 0 || pointer > size_ ||
            cluster_size_ > static_cast<uint64_t>(size_) - pointer) {
            if (reported_ref_issues_.insert(block_slot).second) {
                add(Qcow2FindingCode::RefcountBlockOutOfBounds, Qcow2Severity::High,
                    "refcount table slot " + decU64(block_slot) + " points to invalid "
                    "refcount block offset " + hexU64(pointer) + " (cluster size " +
                    decU64(cluster_size_) + ", file size " + decU64(size_) + ")",
                    pointer / cluster_size_, entry_offset);
            }
            return false;
        }

        refcount_block_cache_[block_slot] = pointer;
        block_offset = pointer;
        return true;
    }

    bool readDeclaredRefcount(uint64_t cluster, uint64_t& value) {
        const uint64_t entry_bits = 1ULL << refcount_order_;  // 1..64
        const uint64_t entries_per_block = (cluster_size_ * 8) / entry_bits;
        const uint64_t block_slot = cluster / entries_per_block;
        const uint64_t entry_index = cluster % entries_per_block;
        const uint64_t rt_slots =
            static_cast<uint64_t>(refcount_table_clusters_) * (cluster_size_ / 8);

        if (block_slot >= rt_slots) {
            if (reported_ref_issues_.insert(block_slot).second) {
                add(Qcow2FindingCode::RefcountTableEntryOutOfRange, Qcow2Severity::High,
                    "cluster " + decU64(cluster) + " belongs to refcount block slot " +
                    decU64(block_slot) + " but the refcount table has only " +
                    decU64(rt_slots) + " slots for refcount_order=" +
                    decU64(refcount_order_),
                    cluster);
            }
            return false;
        }

        uint64_t block_offset = 0;
        if (!resolveRefcountBlock(block_slot, block_offset)) {
            return false;
        }

        if (entry_bits >= 8) {
            const unsigned entry_bytes = static_cast<unsigned>(entry_bits / 8);
            const uint64_t byte_index = entry_index * entry_bytes;
            const uint64_t read_offset = block_offset + byte_index;
            if (read_offset + entry_bytes > size_ ||
                read_offset + entry_bytes > block_offset + cluster_size_) {
                return false;
            }
            value = loadBeInt(data_ + read_offset, entry_bytes);
            return true;
        }

        // Sub-byte widths (1/2/4 bits): big-endian bit packing, first entry in
        // the most significant bits of the first byte.
        const uint64_t bit_position = entry_index * entry_bits;
        const std::size_t byte_offset = static_cast<std::size_t>(block_offset + bit_position / 8);
        const unsigned bit_in_byte = static_cast<unsigned>(bit_position % 8);
        if (byte_offset + 1 > size_) {
            return false;
        }
        uint16_t word = static_cast<uint16_t>(static_cast<uint16_t>(data_[byte_offset]) << 8);
        if (bit_in_byte + entry_bits > 8) {
            if (byte_offset + 2 > size_) {
                return false;
            }
            word |= data_[byte_offset + 1];
        }
        const unsigned shift = 16U - bit_in_byte - static_cast<unsigned>(entry_bits);
        value = (word >> shift) & ((1ULL << entry_bits) - 1);
        return true;
    }

    void compareClusterRefcount(uint64_t cluster, uint64_t true_count) {
        uint64_t declared = 0;
        if (!readDeclaredRefcount(cluster, declared)) {
            return;  // Resolver emitted a precise structural finding.
        }

        if (true_count > 0 && declared == 0) {
            ++report_.refcount_audit.active_zero_count;
            ++report_.refcount_audit.mismatch_count;
            add(Qcow2FindingCode::RefcountActiveButZero, Qcow2Severity::Critical,
                "cluster " + decU64(cluster) +
                " is actively referenced by Header/L1/L2/Refcount structures (computed true "
                "refcount " + decU64(true_count) + ") but its declared refcount is 0; "
                "a later COW allocation may overwrite live metadata/data (write-time "
                "corruption root cause)",
                cluster, 0, true_count, 0);
        } else if (true_count >= 2 && declared == 1) {
            ++report_.refcount_audit.shared_one_count;
            ++report_.refcount_audit.mismatch_count;
            add(Qcow2FindingCode::RefcountSharedButOne, Qcow2Severity::Critical,
                "cluster " + decU64(cluster) + " is shared by " + decU64(true_count) +
                " mapping/structure edges but its declared refcount is 1; multiple virtual "
                "clusters aliasing one host cluster with a forged refcount suppresses COW and "
                "causes silent data pollution",
                cluster, 0, true_count, 1);
        } else if (declared != true_count) {
            ++report_.refcount_audit.mismatch_count;
            const Qcow2Severity severity =
                true_count > 0 ? Qcow2Severity::High : Qcow2Severity::Medium;
            add(Qcow2FindingCode::RefcountMismatch, severity,
                "cluster " + decU64(cluster) + " refcount cross-audit mismatch: computed "
                "true reference count " + decU64(true_count) + " vs declared refcount " +
                decU64(declared),
                cluster, 0, true_count, declared);
        }
    }

    void auditRefcounts() {
        const uint64_t file_clusters = (static_cast<uint64_t>(size_) + cluster_size_ - 1) /
                                        cluster_size_;
        report_.refcount_audit.clusters_scanned = file_clusters;

        for (uint64_t cluster = 0; cluster < file_clusters; ++cluster) {
            uint64_t true_count = 0;
            auto it = true_refs_.find(cluster);
            if (it != true_refs_.end()) {
                true_count = it->second;
            }
            compareClusterRefcount(cluster, true_count);
        }

        // Referenced clusters beyond EOF (e.g. malformed compressed descriptors).
        for (const auto& entry : true_refs_) {
            if (entry.first >= file_clusters) {
                report_.refcount_audit.clusters_scanned++;
                compareClusterRefcount(entry.first, entry.second);
            }
        }
    }
};

}  // namespace

const char* Qcow2FindingCodeName(Qcow2FindingCode code) {
    switch (code) {
        case Qcow2FindingCode::None: return "None";
        case Qcow2FindingCode::TruncatedImage: return "TruncatedImage";
        case Qcow2FindingCode::BadMagic: return "BadMagic";
        case Qcow2FindingCode::UnsupportedVersion: return "UnsupportedVersion";
        case Qcow2FindingCode::HeaderTruncated: return "HeaderTruncated";
        case Qcow2FindingCode::InvalidClusterBits: return "InvalidClusterBits";
        case Qcow2FindingCode::InvalidCryptMethod: return "InvalidCryptMethod";
        case Qcow2FindingCode::EncryptionPresent: return "EncryptionPresent";
        case Qcow2FindingCode::InvalidRefcountOrder: return "InvalidRefcountOrder";
        case Qcow2FindingCode::InvalidHeaderLength: return "InvalidHeaderLength";
        case Qcow2FindingCode::UnknownIncompatibleFeature: return "UnknownIncompatibleFeature";
        case Qcow2FindingCode::ImageMarkedCorrupt: return "ImageMarkedCorrupt";
        case Qcow2FindingCode::DirtyBitSet: return "DirtyBitSet";
        case Qcow2FindingCode::ExternalDataFileFeature: return "ExternalDataFileFeature";
        case Qcow2FindingCode::CompressionFeature: return "CompressionFeature";
        case Qcow2FindingCode::ExtendedL2Unsupported: return "ExtendedL2Unsupported";
        case Qcow2FindingCode::DangerousBackingFile: return "DangerousBackingFile";
        case Qcow2FindingCode::BackingFileOutOfBounds: return "BackingFileOutOfBounds";
        case Qcow2FindingCode::HeaderExtensionLengthOverflow: return "HeaderExtensionLengthOverflow";
        case Qcow2FindingCode::HeaderExtensionBoundaryViolation: return "HeaderExtensionBoundaryViolation";
        case Qcow2FindingCode::HeaderExtensionMissingEndMarker: return "HeaderExtensionMissingEndMarker";
        case Qcow2FindingCode::UnknownHeaderExtension: return "UnknownHeaderExtension";
        case Qcow2FindingCode::BackingFormatExtension: return "BackingFormatExtension";
        case Qcow2FindingCode::L1SizeTooSmall: return "L1SizeTooSmall";
        case Qcow2FindingCode::L1OffsetUnaligned: return "L1OffsetUnaligned";
        case Qcow2FindingCode::L1OffsetInHeaderCluster: return "L1OffsetInHeaderCluster";
        case Qcow2FindingCode::L1TableOutOfBounds: return "L1TableOutOfBounds";
        case Qcow2FindingCode::L1EntryReservedBits: return "L1EntryReservedBits";
        case Qcow2FindingCode::L1EntryUnaligned: return "L1EntryUnaligned";
        case Qcow2FindingCode::L1TargetOverlapsMetadata: return "L1TargetOverlapsMetadata";
        case Qcow2FindingCode::DuplicateL2Table: return "DuplicateL2Table";
        case Qcow2FindingCode::L2TableOutOfBounds: return "L2TableOutOfBounds";
        case Qcow2FindingCode::L2EntryReservedBits: return "L2EntryReservedBits";
        case Qcow2FindingCode::L2ClusterUnaligned: return "L2ClusterUnaligned";
        case Qcow2FindingCode::L2EntryInvalid: return "L2EntryInvalid";
        case Qcow2FindingCode::DataClusterOutOfBounds: return "DataClusterOutOfBounds";
        case Qcow2FindingCode::DataClusterOverlapsMetadata: return "DataClusterOverlapsMetadata";
        case Qcow2FindingCode::CompressedClusterOutOfBounds: return "CompressedClusterOutOfBounds";
        case Qcow2FindingCode::CompressedDescriptorReservedBits: return "CompressedDescriptorReservedBits";
        case Qcow2FindingCode::RefcountTableInvalid: return "RefcountTableInvalid";
        case Qcow2FindingCode::RefcountTableOutOfBounds: return "RefcountTableOutOfBounds";
        case Qcow2FindingCode::RefcountTableEntryOutOfRange: return "RefcountTableEntryOutOfRange";
        case Qcow2FindingCode::RefcountTableEntryUnaligned: return "RefcountTableEntryUnaligned";
        case Qcow2FindingCode::RefcountBlockOutOfBounds: return "RefcountBlockOutOfBounds";
        case Qcow2FindingCode::RefcountBlockMissing: return "RefcountBlockMissing";
        case Qcow2FindingCode::RefcountSelfReference: return "RefcountSelfReference";
        case Qcow2FindingCode::RefcountBlockOverlapsMetadata: return "RefcountBlockOverlapsMetadata";
        case Qcow2FindingCode::RefcountActiveButZero: return "RefcountActiveButZero";
        case Qcow2FindingCode::RefcountSharedButOne: return "RefcountSharedButOne";
        case Qcow2FindingCode::RefcountMismatch: return "RefcountMismatch";
        case Qcow2FindingCode::IoError: return "IoError";
        case Qcow2FindingCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

const char* Qcow2SeverityName(Qcow2Severity severity) {
    switch (severity) {
        case Qcow2Severity::Info: return "INFO";
        case Qcow2Severity::Low: return "LOW";
        case Qcow2Severity::Medium: return "MEDIUM";
        case Qcow2Severity::High: return "HIGH";
        case Qcow2Severity::Critical: return "CRITICAL";
    }
    return "?";
}

bool Qcow2Report::accepted() const {
    for (const Qcow2Finding& finding : findings) {
        if (static_cast<int>(finding.severity) >= static_cast<int>(block_severity)) {
            return false;
        }
    }
    return true;
}

bool Qcow2Report::has(Qcow2FindingCode code) const {
    return find(code) != nullptr;
}

size_t Qcow2Report::count(Qcow2FindingCode code) const {
    size_t result = 0;
    for (const Qcow2Finding& finding : findings) {
        if (finding.code == code) {
            ++result;
        }
    }
    return result;
}

const Qcow2Finding* Qcow2Report::find(Qcow2FindingCode code) const {
    for (const Qcow2Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

std::vector<const Qcow2Finding*> Qcow2Report::findAll(Qcow2FindingCode code) const {
    std::vector<const Qcow2Finding*> result;
    for (const Qcow2Finding& finding : findings) {
        if (finding.code == code) {
            result.push_back(&finding);
        }
    }
    return result;
}

int Qcow2Report::exitCode() const {
    if (has(Qcow2FindingCode::IoError)) {
        return 2;
    }
    return accepted() ? 0 : 1;
}

std::string Qcow2Report::summarize() const {
    std::ostringstream out;
    out << "QCOW2 inspection: " << (header.version == 0 ? "unknown" : std::to_string(header.version))
        << " version, cluster_bits=" << header.cluster_bits
        << " (" << header.cluster_size << " bytes), virtual_size=" << header.virtual_size
        << ", file_size=" << file_size << '\n';
    out << "findings: " << findings.size() << " ("
        << (accepted() ? "ACCEPTED" : "BLOCKED") << ")\n";
    for (const Qcow2Finding& finding : findings) {
        out << "  [" << Qcow2SeverityName(finding.severity) << "] "
            << Qcow2FindingCodeName(finding.code);
        if (finding.cluster_index != kQcow2NoCluster) {
            out << " cluster=" << finding.cluster_index;
        }
        out << ": " << finding.message << '\n';
    }
    return out.str();
}

bool Qcow2Inspector::isQcow2(const uint8_t* data, std::size_t size) {
    return data != nullptr && size >= 4 && loadBe32(data) == kQcowMagic;
}

Qcow2Report Qcow2Inspector::inspect(const uint8_t* data, std::size_t size) const {
    try {
        Scanner scanner(policy_, data, size);
        return scanner.run();
    } catch (const std::exception& ex) {
        Qcow2Report report;
        report.block_severity = policy_.block_severity;
        report.file_size = size;
        Qcow2Finding finding;
        finding.code = Qcow2FindingCode::InternalError;
        finding.severity = Qcow2Severity::Critical;
        finding.message = std::string("inspector internal error: ") + ex.what();
        report.findings.push_back(std::move(finding));
        return report;
    }
}

Qcow2Report Qcow2Inspector::inspectFile(const std::string& path) const {
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        Qcow2Report report;
        report.block_severity = policy_.block_severity;
        Qcow2Finding finding;
        finding.code = Qcow2FindingCode::IoError;
        finding.severity = Qcow2Severity::Critical;
        finding.message = "cannot open image file for reading: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }

    stream.seekg(0, std::ios::end);
    const std::streamoff length = stream.tellg();
    if (length < 0) {
        Qcow2Report report;
        report.block_severity = policy_.block_severity;
        Qcow2Finding finding;
        finding.code = Qcow2FindingCode::IoError;
        finding.severity = Qcow2Severity::Critical;
        finding.message = "cannot determine image file size: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }
    stream.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0 && !stream.read(reinterpret_cast<char*>(buffer.data()), length)) {
        Qcow2Report report;
        report.block_severity = policy_.block_severity;
        report.file_size = static_cast<uint64_t>(length);
        Qcow2Finding finding;
        finding.code = Qcow2FindingCode::IoError;
        finding.severity = Qcow2Severity::Critical;
        finding.message = "failed to read image file completely: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }
    return inspect(buffer);
}

}  // namespace qcow2
