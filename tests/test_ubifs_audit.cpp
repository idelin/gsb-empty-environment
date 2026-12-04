#include "ubifs_audit/ubifs_audit.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace ubifs_audit;

namespace {

int g_check_failures = 0;

#define CHECK(condition)                                                                 \
    do {                                                                                 \
        if (!(condition)) {                                                              \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": "       \
                      << #condition << '\n';                                             \
            ++g_check_failures;                                                          \
        }                                                                                \
    } while (0)

void putLe16(std::uint8_t* pointer, std::uint16_t value) {
    pointer[0] = static_cast<std::uint8_t>(value & 0xFFU);
    pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

void putLe32(std::uint8_t* pointer, std::uint32_t value) {
    pointer[0] = static_cast<std::uint8_t>(value & 0xFFU);
    pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    pointer[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    pointer[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

void putLe64(std::uint8_t* pointer, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        pointer[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU);
    }
}

std::array<std::uint8_t, 8> makeKey8(std::uint32_t inode, KeyType type,
                                     std::uint32_t extra) {
    std::array<std::uint8_t, 8> key{};
    putLe32(key.data(), (inode << 3) | static_cast<std::uint32_t>(type));
    putLe32(key.data() + 4, extra);
    return key;
}

std::array<std::uint8_t, 16> makeKey16(std::uint32_t inode, KeyType type,
                                       std::uint32_t extra) {
    std::array<std::uint8_t, 16> key{};
    const auto simple = makeKey8(inode, type, extra);
    std::memcpy(key.data(), simple.data(), simple.size());
    return key;
}

struct ImageBuilder {
    std::uint32_t leb_size;
    std::uint32_t leb_count;
    std::vector<std::uint8_t> image;

    explicit ImageBuilder(std::uint32_t lebSize = 4096, std::uint32_t lebCount = 8)
        : leb_size(lebSize),
          leb_count(lebCount),
          image(static_cast<std::size_t>(static_cast<std::uint64_t>(lebSize) *
                                         lebCount),
                0) {}

    std::size_t absolute(std::uint32_t leb, std::uint64_t offset) const {
        return static_cast<std::size_t>(
            static_cast<std::uint64_t>(leb) * leb_size + offset);
    }

    void put16(std::uint32_t leb, std::uint64_t offset, std::uint16_t value) {
        putLe16(image.data() + absolute(leb, offset), value);
    }

    void put32(std::uint32_t leb, std::uint64_t offset, std::uint32_t value) {
        putLe32(image.data() + absolute(leb, offset), value);
    }

    void put64(std::uint32_t leb, std::uint64_t offset, std::uint64_t value) {
        putLe64(image.data() + absolute(leb, offset), value);
    }

    void fill(std::uint32_t leb, std::uint64_t offset, std::uint32_t length,
              std::uint8_t value = 0) {
        std::fill(image.begin() + static_cast<std::ptrdiff_t>(absolute(leb, offset)),
                  image.begin() +
                      static_cast<std::ptrdiff_t>(absolute(leb, offset) + length),
                  value);
    }

    void writeHeader(std::uint32_t leb, std::uint64_t offset, NodeType type,
                     std::uint32_t length, std::uint64_t sequence = 1) {
        std::uint8_t* pointer = image.data() + absolute(leb, offset);
        putLe32(pointer + 0, UBIFS_NODE_MAGIC);
        putLe32(pointer + 4, 0);
        putLe64(pointer + 8, sequence);
        putLe32(pointer + 16, length);
        pointer[20] = static_cast<std::uint8_t>(type);
        pointer[21] = 0;
        pointer[22] = 0;
        pointer[23] = 0;
    }

    void finalizeCrc(std::uint32_t leb, std::uint64_t offset,
                     std::uint32_t length) {
        std::uint8_t* pointer = image.data() + absolute(leb, offset);
        const std::uint32_t crc =
            crc32Ubifs(pointer + 8, static_cast<std::size_t>(length - 8));
        putLe32(pointer + 4, crc);
    }
};

struct BranchSpec {
    std::uint32_t leb;
    std::uint64_t offset;
    std::uint32_t length;
    std::array<std::uint8_t, 8> key;
};

void writeSuperblock(ImageBuilder& builder) {
    constexpr std::uint32_t length = 4096;
    builder.fill(0, 0, length);
    builder.writeHeader(0, 0, NodeType::Superblock, length, 1);
    builder.image[builder.absolute(0, 26)] = 0;  // key_hash: R5
    builder.image[builder.absolute(0, 27)] = 0;  // key_fmt: simple
    builder.put32(0, 28, 0);                    // flags
    builder.put32(0, 32, builder.leb_size);      // min_io_size
    builder.put32(0, 36, builder.leb_size);     // leb_size
    builder.put32(0, 40, builder.leb_count);     // leb_cnt
    builder.put32(0, 44, builder.leb_count);     // max_leb_cnt
    builder.put64(0, 48, 1U << 20);             // max_bud_bytes
    builder.put32(0, 56, 2);                    // log_lebs
    builder.put32(0, 60, 2);                    // lpt_lebs
    builder.put32(0, 64, 1);                   // orph_lebs
    builder.put32(0, 68, 1);                    // jhead_cnt
    builder.put32(0, 72, 8);                    // fanout
    builder.put32(0, 76, 1);                    // lsave_cnt
    builder.put32(0, 80, 4);                    // fmt_version
    builder.put16(0, 84, 0);                    // default_compr: none
    builder.put32(0, 88, 0);                   // rp_uid
    builder.put32(0, 92, 0);                   // rp_gid
    builder.put64(0, 96, 0);                   // rp_size
    builder.put32(0, 104, 1);                  // time_gran
    builder.put32(0, 124, 0);                  // ro_compat_version
    builder.finalizeCrc(0, 0, length);
}

std::uint32_t writeMaster(ImageBuilder& builder, std::uint32_t leb,
                         std::uint64_t offset, std::uint32_t root_leb,
                         std::uint32_t root_offset, std::uint32_t root_length,
                         std::uint64_t commit_number = 1) {
    constexpr std::uint32_t length = 512;
    builder.fill(leb, offset, length);
    builder.writeHeader(leb, offset, NodeType::Master, length, commit_number + 100);
    builder.put64(leb, offset + 24, 10);  // highest_inum
    builder.put64(leb, offset + 32, commit_number);
    builder.put32(leb, offset + 40, 0);  // flags
    builder.put32(leb, offset + 44, 3);  // log_lnum
    builder.put32(leb, offset + 48, root_leb);
    builder.put32(leb, offset + 52, root_offset);
    builder.put32(leb, offset + 56, root_length);
    builder.put32(leb, offset + 60, 0xFFFFFFFFU);  // gc_lnum unset
    builder.finalizeCrc(leb, offset, length);
    return length;
}

std::uint32_t writeInode(ImageBuilder& builder, std::uint32_t leb,
                        std::uint64_t offset, std::uint32_t inode_number = 1,
                        std::uint32_t length = 160) {
    builder.fill(leb, offset, length);
    builder.writeHeader(leb, offset, NodeType::Inode, length, 200 + inode_number);
    const auto key = makeKey16(inode_number, KeyType::Inode, 0);
    std::memcpy(builder.image.data() + builder.absolute(leb, offset + 24), key.data(),
                key.size());
    builder.put32(leb, offset + 108, 0x41EDU);  // S_IFDIR | 0755 in this fixture
    builder.finalizeCrc(leb, offset, length);
    return length;
}

std::uint32_t writeDent(ImageBuilder& builder, std::uint32_t leb,
                        std::uint64_t offset, std::uint64_t parent_inode,
                        std::uint64_t child_inode, const std::string& name,
                        std::uint8_t target_type = 1, bool terminate = true,
                        std::uint32_t key_extra = 0) {
    const auto name_bytes = static_cast<std::uint32_t>(name.size());
    const std::uint32_t length = 56U + name_bytes + (terminate ? 1U : 0U);
    builder.fill(leb, offset, length);
    builder.writeHeader(leb, offset, NodeType::Dent, length, 300 + child_inode);
    const auto key = makeKey16(static_cast<std::uint32_t>(parent_inode),
                               KeyType::Dent, key_extra);
    std::memcpy(builder.image.data() + builder.absolute(leb, offset + 24), key.data(),
                key.size());
    builder.put64(leb, offset + 40, child_inode);
    builder.image[builder.absolute(leb, offset + 48)] = 0;  // padding1
    builder.image[builder.absolute(leb, offset + 49)] = target_type;
    builder.put16(leb, offset + 50, static_cast<std::uint16_t>(name_bytes));
    builder.put32(leb, offset + 52, 0);  // cookie / padding2
    std::memcpy(builder.image.data() + builder.absolute(leb, offset + 56),
                name.data(), name.size());
    if (terminate) {
        builder.image[builder.absolute(leb, offset + 56 + name_bytes)] = 0;
    }
    builder.finalizeCrc(leb, offset, length);
    return length;
}

std::uint32_t writeData(ImageBuilder& builder, std::uint32_t leb,
                       std::uint64_t offset, std::uint32_t inode_number,
                       std::uint32_t block, const std::string& payload) {
    const std::uint32_t length = 48U + static_cast<std::uint32_t>(payload.size());
    builder.fill(leb, offset, length);
    builder.writeHeader(leb, offset, NodeType::Data, length, 400 + block);
    const auto key = makeKey16(inode_number, KeyType::Data, block);
    std::memcpy(builder.image.data() + builder.absolute(leb, offset + 24), key.data(),
                key.size());
    builder.put32(leb, offset + 40, static_cast<std::uint32_t>(payload.size()));
    builder.put16(leb, offset + 44, 0);  // UBIFS_COMPR_NONE
    std::memcpy(builder.image.data() + builder.absolute(leb, offset + 48),
                payload.data(), payload.size());
    builder.finalizeCrc(leb, offset, length);
    return length;
}

std::uint32_t writeIndex(ImageBuilder& builder, std::uint32_t leb,
                       std::uint64_t offset, std::uint16_t level,
                       const std::vector<BranchSpec>& branches) {
    const std::uint16_t child_count = static_cast<std::uint16_t>(branches.size());
    const std::uint32_t length =
        28U + static_cast<std::uint32_t>(branches.size()) * 20U;
    builder.fill(leb, offset, length);
    builder.writeHeader(leb, offset, NodeType::Index, length, 500 + level);
    builder.put16(leb, offset + 24, child_count);
    builder.put16(leb, offset + 26, level);
    for (std::size_t i = 0; i < branches.size(); ++i) {
        const BranchSpec& branch = branches[i];
        const std::size_t position =
            builder.absolute(leb, offset) + 28 + i * 20;
        putLe32(builder.image.data() + position + 0, branch.leb);
        putLe32(builder.image.data() + position + 4,
                static_cast<std::uint32_t>(branch.offset));
        putLe32(builder.image.data() + position + 8, branch.length);
        std::memcpy(builder.image.data() + position + 12, branch.key.data(),
                    branch.key.size());
    }
    builder.finalizeCrc(leb, offset, length);
    return length;
}

std::vector<std::uint8_t> buildValidImage() {
    ImageBuilder builder;
    writeSuperblock(builder);

    const std::uint32_t inode_length = writeInode(builder, 4, 0, 1, 160);
    const std::uint32_t data_length =
        writeData(builder, 4, 160, 1, 0, "0123456789abcdef");
    const std::uint32_t etc_length =
        writeDent(builder, 4, 256, 1, 2, "etc", 1, true, 1);
    const std::uint32_t home_length =
        writeDent(builder, 4, 320, 1, 3, "home", 1, true, 2);
    const std::uint32_t passwd_length =
        writeDent(builder, 4, 384, 1, 4, "passwd", 0, true, 3);

    const std::uint32_t child_a_length = writeIndex(
        builder, 3, 256, 0,
        {{4, 0, inode_length, makeKey8(1, KeyType::Inode, 0)},
         {4, 160, data_length, makeKey8(1, KeyType::Data, 0)}});
    const std::uint32_t child_b_length = writeIndex(
        builder, 3, 512, 0,
        {{4, 256, etc_length, makeKey8(1, KeyType::Dent, 1)},
         {4, 320, home_length, makeKey8(1, KeyType::Dent, 2)},
         {4, 384, passwd_length, makeKey8(1, KeyType::Dent, 3)}});
    const std::uint32_t root_length = writeIndex(
        builder, 3, 0, 1,
        {{3, 256, child_a_length, makeKey8(1, KeyType::Inode, 0)},
         {3, 512, child_b_length, makeKey8(1, KeyType::Dent, 1)}});

    writeMaster(builder, 1, 0, 3, 0, root_length, 1);
    writeMaster(builder, 2, 0, 3, 0, root_length, 1);
    return builder.image;
}

bool hasCode(const Report& report, AlertCode code) {
    return std::any_of(report.alerts.begin(), report.alerts.end(),
                       [code](const Alert& alert) { return alert.code == code; });
}

const Alert* findAlert(const Report& report, AlertCode code) {
    for (const Alert& alert : report.alerts) {
        if (alert.code == code) {
            return &alert;
        }
    }
    return nullptr;
}

void patchLe32(std::vector<std::uint8_t>& image, std::uint32_t leb_size,
               std::uint32_t leb, std::uint64_t offset, std::uint32_t value) {
    const std::size_t position =
        static_cast<std::size_t>(static_cast<std::uint64_t>(leb) * leb_size + offset);
    putLe32(image.data() + position, value);
}

void recalculateCrc(std::vector<std::uint8_t>& image, std::uint32_t leb_size,
                    std::uint32_t leb, std::uint64_t offset, std::uint32_t length) {
    const std::size_t position =
        static_cast<std::size_t>(static_cast<std::uint64_t>(leb) * leb_size + offset);
    const std::uint32_t crc =
        crc32Ubifs(image.data() + position + 8, static_cast<std::size_t>(length - 8));
    putLe32(image.data() + position + 4, crc);
}

void zeroLeb(std::vector<std::uint8_t>& image, std::uint32_t leb_size,
             std::uint32_t leb) {
    const auto begin =
        image.begin() + static_cast<std::ptrdiff_t>(
                            static_cast<std::uint64_t>(leb) * leb_size);
    std::fill(begin, begin + leb_size, 0);
}

std::vector<std::uint8_t> buildDentImage(const std::string& name,
                                        std::uint8_t target_type = 1,
                                        std::uint64_t parent = 1,
                                        std::uint64_t child = 2,
                                        bool terminate = true) {
    ImageBuilder builder;
    writeSuperblock(builder);
    const std::uint32_t dent_length =
        writeDent(builder, 4, 0, parent, child, name, target_type, terminate, 0);
    const std::uint32_t root_length = writeIndex(
        builder, 3, 0, 0,
        {{4, 0, dent_length, makeKey8(static_cast<std::uint32_t>(parent),
                                      KeyType::Dent, 0)}});
    writeMaster(builder, 1, 0, 3, 0, root_length, 1);
    return builder.image;
}

void testValidLayout() {
    const std::vector<std::uint8_t> image = buildValidImage();
    const Report report = analyzeImage(image);
    if (!report.clean()) {
        std::cout << report.toText() << '\n' << report.toJson() << '\n';
    }
    CHECK(report.clean());
    CHECK(report.nodes.size() == 11U);
    CHECK(report.branches.size() == 7U);
    CHECK(report.dent_node_count == 3U);
    CHECK(report.index_node_count == 3U);
    CHECK(report.superblock_valid);
    CHECK(report.master_valid);
    CHECK(report.index_root_valid);
    CHECK(report.alertCount(Severity::Critical) == 0U);
    CHECK(report.alertCount(Severity::High) == 0U);
}

void testEmptyAndTruncatedBuffers() {
    const Report empty_report = analyzeImage(nullptr, 0);
    CHECK(hasCode(empty_report, AlertCode::EmptyImage));

    const std::vector<std::uint8_t> tiny(10, 0);
    const Report tiny_report = analyzeImage(tiny);
    CHECK(hasCode(tiny_report, AlertCode::ImageBufferTooSmall));

    const std::vector<std::uint8_t> valid = buildValidImage();
    const std::vector<std::uint8_t> truncated(valid.begin(), valid.begin() + 128);
    const Report truncated_report = analyzeImage(truncated);
    CHECK(hasCode(truncated_report, AlertCode::ImageTruncated));
}

void testSuperblockAttacks() {
    std::vector<std::uint8_t> bad_magic = buildValidImage();
    bad_magic[0] ^= 0xFFU;
    const Report magic_report = analyzeImage(bad_magic);
    CHECK(hasCode(magic_report, AlertCode::SuperblockMagic));
    const Alert* magic_alert = findAlert(magic_report, AlertCode::SuperblockMagic);
    CHECK(magic_alert != nullptr);
    CHECK(magic_alert->severity == Severity::Critical);

    std::vector<std::uint8_t> bad_crc = buildValidImage();
    bad_crc[100] ^= 0x01U;
    const Report crc_report = analyzeImage(bad_crc);
    CHECK(hasCode(crc_report, AlertCode::SuperblockChecksum));
    CHECK(!crc_report.superblock_valid);

    std::vector<std::uint8_t> node_bad_crc = buildValidImage();
    node_bad_crc[4U * 4096U + 100U] ^= 0x01U;  // Inode node payload/field area
    const Report node_crc_report = analyzeImage(node_bad_crc);
    CHECK(hasCode(node_crc_report, AlertCode::CommonHeaderChecksum));

    std::vector<std::uint8_t> node_bad_magic = buildValidImage();
    node_bad_magic[4U * 4096U] ^= 0xFFU;  // Inode common header magic
    const Report node_magic_report = analyzeImage(node_bad_magic);
    CHECK(hasCode(node_magic_report, AlertCode::CommonHeaderMagic));
    CHECK(hasCode(node_magic_report, AlertCode::IndexPointerTarget));

    std::vector<std::uint8_t> short_sb = buildValidImage();
    patchLe32(short_sb, 4096, 0, 16, 64);
    const Report short_report = analyzeImage(short_sb);
    CHECK(hasCode(short_report, AlertCode::SuperblockTruncated));
    CHECK(hasCode(short_report, AlertCode::SuperblockChecksum));

    Options options;
    options.leb_size = 8192;
    const Report mismatch_report = analyzeImage(buildValidImage(), options);
    CHECK(hasCode(mismatch_report, AlertCode::GeometryMismatch));
}

void testMasterAndRootAttacks() {
    std::vector<std::uint8_t> missing_master = buildValidImage();
    zeroLeb(missing_master, 4096, 1);
    zeroLeb(missing_master, 4096, 2);
    const Report missing_report = analyzeImage(missing_master);
    CHECK(hasCode(missing_report, AlertCode::MasterMissing));

    std::vector<std::uint8_t> bad_root_leb = buildValidImage();
    patchLe32(bad_root_leb, 4096, 1, 32, 2);
    patchLe32(bad_root_leb, 4096, 1, 48, 99);
    recalculateCrc(bad_root_leb, 4096, 1, 0, 512);
    const Report root_leb_report = analyzeImage(bad_root_leb);
    CHECK(hasCode(root_leb_report, AlertCode::IndexRootOutOfRange));
    CHECK(root_leb_report.commit_number == 2);

    std::vector<std::uint8_t> root_cross = buildValidImage();
    patchLe32(root_cross, 4096, 1, 32, 2);
    patchLe32(root_cross, 4096, 1, 48, 3);
    patchLe32(root_cross, 4096, 1, 52, 4080);
    patchLe32(root_cross, 4096, 1, 56, 64);
    recalculateCrc(root_cross, 4096, 1, 0, 512);
    const Report cross_report = analyzeImage(root_cross);
    CHECK(hasCode(cross_report, AlertCode::IndexRootOutOfRange));

    std::vector<std::uint8_t> wrong_root_type = buildValidImage();
    patchLe32(wrong_root_type, 4096, 1, 32, 2);
    patchLe32(wrong_root_type, 4096, 1, 48, 0);
    patchLe32(wrong_root_type, 4096, 1, 52, 0);
    patchLe32(wrong_root_type, 4096, 1, 56, 4096);
    recalculateCrc(wrong_root_type, 4096, 1, 0, 512);
    const Report wrong_type_report = analyzeImage(wrong_root_type);
    CHECK(hasCode(wrong_type_report, AlertCode::IndexRootHeader));
}

void testIndexKeyAndPointerAttacks() {
    ImageBuilder key_builder;
    writeSuperblock(key_builder);
    writeData(key_builder, 4, 0, 1, 0, "0123456789abcdef");
    writeData(key_builder, 4, 128, 1, 1, "fedcba9876543210");
    const std::uint32_t key_root_length = writeIndex(
        key_builder, 3, 0, 0,
        {{4, 0, 64, makeKey8(1, KeyType::Dent, 2)},
         {4, 128, 64, makeKey8(1, KeyType::Dent, 1)}});
    writeMaster(key_builder, 1, 0, 3, 0, key_root_length, 1);
    const Report key_report = analyzeImage(key_builder.image);
    CHECK(hasCode(key_report, AlertCode::IndexKeyOrder));
    const Alert* key_alert = findAlert(key_report, AlertCode::IndexKeyOrder);
    CHECK(key_alert != nullptr);
    CHECK(key_alert->severity == Severity::High);

    ImageBuilder truncated_builder;
    writeSuperblock(truncated_builder);
    writeData(truncated_builder, 4, 0, 1, 0, "0123456789abcdef");
    const std::uint32_t truncated_root_length = writeIndex(
        truncated_builder, 3, 0, 0,
        {{4, 0, 64, makeKey8(1, KeyType::Data, 0)}});
    truncated_builder.put16(3, 24, 10);
    truncated_builder.finalizeCrc(3, 0, truncated_root_length);
    writeMaster(truncated_builder, 1, 0, 3, 0, truncated_root_length, 1);
    const Report truncated_report = analyzeImage(truncated_builder.image);
    CHECK(hasCode(truncated_report, AlertCode::IndexBranchTruncated));

    ImageBuilder pointer_builder;
    writeSuperblock(pointer_builder);
    const std::uint32_t pointer_root_length = writeIndex(
        pointer_builder, 3, 0, 0,
        {{99, 0, 64, makeKey8(1, KeyType::Inode, 0)}});
    writeMaster(pointer_builder, 1, 0, 3, 0, pointer_root_length, 1);
    const Report pointer_report = analyzeImage(pointer_builder.image);
    CHECK(hasCode(pointer_report, AlertCode::IndexPointerOutOfRange));

    ImageBuilder cycle_builder;
    writeSuperblock(cycle_builder);
    writeIndex(cycle_builder, 3, 256, 1,
               {{3, 0, 48, makeKey8(1, KeyType::Inode, 0)}});
    const std::uint32_t cycle_root_length = writeIndex(
        cycle_builder, 3, 0, 1,
        {{3, 256, 48, makeKey8(1, KeyType::Inode, 0)}});
    writeMaster(cycle_builder, 1, 0, 3, 0, cycle_root_length, 1);
    const Report cycle_report = analyzeImage(cycle_builder.image);
    CHECK(hasCode(cycle_report, AlertCode::IndexAncestorCycle));
    const Alert* cycle_alert = findAlert(cycle_report, AlertCode::IndexAncestorCycle);
    CHECK(cycle_alert != nullptr);
    CHECK(cycle_alert->detail.find("LEB 3:0") != std::string::npos);
}

void testLengthBoundaryAndOverlap() {
    for (auto type : {NodeType::Inode, NodeType::Dent, NodeType::Data}) {
        std::vector<std::uint8_t> image = buildValidImage();
        const std::size_t position = 4U * 4096U + 4000U;
        putLe32(image.data() + position + 0, UBIFS_NODE_MAGIC);
        putLe32(image.data() + position + 4, 0);
        putLe64(image.data() + position + 8, 999);
        putLe32(image.data() + position + 16, 128);
        image[position + 20] = static_cast<std::uint8_t>(type);
        const Report report = analyzeImage(image);
        CHECK(hasCode(report, AlertCode::NodeCrossesLeb));
    }

    std::vector<std::uint8_t> overflow_image = buildValidImage();
    const std::size_t overflow_position = 5U * 4096U;
    putLe32(overflow_image.data() + overflow_position + 0, UBIFS_NODE_MAGIC);
    putLe32(overflow_image.data() + overflow_position + 4, 0);
    putLe64(overflow_image.data() + overflow_position + 8, 999);
    putLe32(overflow_image.data() + overflow_position + 16, 0xFFFFFFF0U);
    overflow_image[overflow_position + 20] =
        static_cast<std::uint8_t>(NodeType::Dent);
    const Report overflow_report = analyzeImage(overflow_image);
    CHECK(hasCode(overflow_report, AlertCode::NodeLengthOverflow));

    ImageBuilder overlap_builder;
    writeSuperblock(overlap_builder);
    overlap_builder.fill(4, 0, 128);
    overlap_builder.writeHeader(4, 0, NodeType::Inode, 128, 600);
    const auto outer_key = makeKey16(1, KeyType::Inode, 0);
    std::memcpy(overlap_builder.image.data() + overlap_builder.absolute(4, 24),
                outer_key.data(), outer_key.size());
    overlap_builder.finalizeCrc(4, 0, 128);

    overlap_builder.fill(4, 64, 80);
    overlap_builder.writeHeader(4, 64, NodeType::Dent, 80, 601);
    const auto inner_key = makeKey16(1, KeyType::Dent, 0);
    std::memcpy(overlap_builder.image.data() + overlap_builder.absolute(4, 88),
                inner_key.data(), inner_key.size());
    overlap_builder.put64(4, 64 + 40, 2);
    overlap_builder.image[overlap_builder.absolute(4, 64 + 49)] = 1;
    overlap_builder.put16(4, 64 + 50, 1);
    overlap_builder.image[overlap_builder.absolute(4, 64 + 56)] = 'x';
    overlap_builder.finalizeCrc(4, 64, 80);
    overlap_builder.finalizeCrc(4, 0, 128);

    const Report overlap_report = analyzeImage(overlap_builder.image);
    if (!hasCode(overlap_report, AlertCode::NodeIntervalOverlap)) {
        std::cout << overlap_report.toText() << '\n';
    }
    CHECK(hasCode(overlap_report, AlertCode::NodeIntervalOverlap));
}

void testDentNamesAndDirectoryCycles() {
    const Report slash_report = analyzeImage(buildDentImage("a/b"));
    CHECK(hasCode(slash_report, AlertCode::DentNameSeparator));
    const Alert* slash_alert = findAlert(slash_report, AlertCode::DentNameSeparator);
    CHECK(slash_alert != nullptr);
    CHECK(slash_alert->severity == Severity::Critical);

    const Report backslash_report = analyzeImage(buildDentImage("a\\b"));
    CHECK(hasCode(backslash_report, AlertCode::DentNameSeparator));

    const Report reserved_report = analyzeImage(buildDentImage(".."));
    CHECK(hasCode(reserved_report, AlertCode::DentNameReserved));

    const std::string nul_name("a\0b", 3);
    const Report nul_report = analyzeImage(buildDentImage(nul_name));
    CHECK(hasCode(nul_report, AlertCode::DentNameNul));

    ImageBuilder length_builder;
    writeSuperblock(length_builder);
    const std::uint32_t dent_length =
        writeDent(length_builder, 4, 0, 1, 2, "x", 1, false, 0);
    length_builder.put16(4, 50, 255);
    length_builder.finalizeCrc(4, 0, dent_length);
    const std::uint32_t length_root_length = writeIndex(
        length_builder, 3, 0, 0,
        {{4, 0, dent_length, makeKey8(1, KeyType::Dent, 0)}});
    writeMaster(length_builder, 1, 0, 3, 0, length_root_length, 1);
    const Report name_length_report = analyzeImage(length_builder.image);
    CHECK(hasCode(name_length_report, AlertCode::DentNameLength));

    ImageBuilder cycle_builder;
    writeSuperblock(cycle_builder);
    const std::uint32_t dent_a =
        writeDent(cycle_builder, 4, 0, 2, 3, "a", 1, true, 0);
    const std::uint32_t dent_b =
        writeDent(cycle_builder, 4, 128, 3, 2, "b", 1, true, 0);
    const std::uint32_t root_length = writeIndex(
        cycle_builder, 3, 0, 0,
        {{4, 0, dent_a, makeKey8(2, KeyType::Dent, 0)},
         {4, 128, dent_b, makeKey8(3, KeyType::Dent, 0)}});
    writeMaster(cycle_builder, 1, 0, 3, 0, root_length, 1);
    const Report cycle_report = analyzeImage(cycle_builder.image);
    if (!hasCode(cycle_report, AlertCode::DentParentCycle)) {
        std::cout << cycle_report.toText() << '\n';
    }
    CHECK(hasCode(cycle_report, AlertCode::DentParentCycle));
    const Alert* directory_cycle = findAlert(cycle_report, AlertCode::DentParentCycle);
    CHECK(directory_cycle != nullptr);
    CHECK(directory_cycle->severity == Severity::Critical);
    CHECK(directory_cycle->detail.find("2 -> 3 -> 2") != std::string::npos);

    const Report self_cycle_report = analyzeImage(buildDentImage("loop", 1, 2, 2));
    CHECK(hasCode(self_cycle_report, AlertCode::DentParentCycle));
}

void testJsonSerialization() {
    const Report attack = analyzeImage(buildDentImage("../escape"));
    const std::string json = attack.toJson();
    CHECK(json.find("\"code\":\"UBIFS_DENT_NAME_SEPARATOR\"") != std::string::npos);
    CHECK(json.find("\"severity\":\"critical\"") != std::string::npos);

    const Report valid = analyzeImage(buildValidImage());
    const std::string valid_json = valid.toJson();
    CHECK(valid_json.find("\"clean\":true") != std::string::npos);
    CHECK(valid.toText().find("UBIFS static audit report") != std::string::npos);
}

}  // namespace

int main() {
    testValidLayout();
    testEmptyAndTruncatedBuffers();
    testSuperblockAttacks();
    testMasterAndRootAttacks();
    testIndexKeyAndPointerAttacks();
    testLengthBoundaryAndOverlap();
    testDentNamesAndDirectoryCycles();
    testJsonSerialization();

    if (g_check_failures != 0) {
        std::cerr << g_check_failures << " unit check(s) failed\n";
        return 1;
    }
    std::cout << "All UBIFS audit unit tests passed\n";
    return 0;
}
