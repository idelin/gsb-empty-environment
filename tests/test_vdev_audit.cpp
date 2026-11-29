#include "vdev_audit.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using vdev_audit::ByteOrder;
using vdev_audit::ChecksumAlgorithm;
using vdev_audit::FindingCode;

constexpr std::uint64_t kImageSize = 16ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kSlotSize = vdev_audit::kUberblockSlotSize;
constexpr std::uint64_t kBlkptrSize = 128ULL;
constexpr std::uint64_t kObjsetBlockSize = 1024ULL;

int g_failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++g_failures;
    }
}

std::uint64_t read_u64(const std::uint8_t* data, ByteOrder order) {
    std::uint64_t value = 0;
    if (order == ByteOrder::Little) {
        for (unsigned int i = 0; i < 8U; ++i) {
            value |= static_cast<std::uint64_t>(data[i]) << (i * 8U);
        }
        return value;
    }
    for (unsigned int i = 0; i < 8U; ++i) {
        value = (value << 8U) | static_cast<std::uint64_t>(data[i]);
    }
    return value;
}

void write_u16(std::uint8_t* data, std::uint16_t value, ByteOrder order) {
    if (order == ByteOrder::Little) {
        data[0] = static_cast<std::uint8_t>(value & 0xffU);
        data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    } else {
        data[0] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
        data[1] = static_cast<std::uint8_t>(value & 0xffU);
    }
}

void write_u64(std::uint8_t* data, std::uint64_t value, ByteOrder order) {
    if (order == ByteOrder::Little) {
        for (unsigned int i = 0; i < 8U; ++i) {
            data[i] = static_cast<std::uint8_t>(
                (value >> (i * 8U)) & 0xffU);
        }
    } else {
        for (unsigned int i = 0; i < 8U; ++i) {
            data[i] = static_cast<std::uint8_t>(
                (value >> ((7U - i) * 8U)) & 0xffU);
        }
    }
}

std::string hex_bytes(const std::uint8_t* data, std::size_t size) {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < size; ++i) {
        stream << std::setw(2) << static_cast<unsigned int>(data[i]);
    }
    return stream.str();
}

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1ULL) & ~(alignment - 1ULL);
}

struct RawBp {
    std::array<std::uint8_t, kBlkptrSize> raw{};
    std::vector<std::uint64_t> physical;
    std::uint64_t psize = 0;
    std::uint64_t asize = 0;
    ByteOrder order = ByteOrder::Little;
};

class ImageBuilder {
public:
    explicit ImageBuilder(ByteOrder order = ByteOrder::Little)
        : order_(order), bytes_(static_cast<std::size_t>(kImageSize), 0U) {}

    [[nodiscard]] ByteOrder order() const noexcept { return order_; }
    [[nodiscard]] std::uint8_t* data() noexcept { return bytes_.data(); }
    [[nodiscard]] const std::uint8_t* data() const noexcept {
        return bytes_.data();
    }
    [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }

    [[nodiscard]] std::uint64_t reserve(std::uint64_t size) {
        next_ = align_up(next_, 512U);
        const std::uint64_t result = next_;
        next_ += align_up(size, 512U);
        if (next_ > kImageSize - vdev_audit::kTailReserve) {
            throw std::runtime_error("test image fixture overflow");
        }
        return result;
    }

    void write(std::uint64_t physical, const std::vector<std::uint8_t>& data) {
        if (physical < vdev_audit::kDataStart ||
            data.size() > bytes_.size() ||
            physical > bytes_.size() - data.size()) {
            throw std::runtime_error("test fixture write out of range");
        }
        std::memcpy(bytes_.data() + static_cast<std::size_t>(physical),
                    data.data(), data.size());
    }

    void flip(std::uint64_t physical, std::size_t offset,
              std::uint8_t mask = 0x01U) {
        bytes_[static_cast<std::size_t>(physical + offset)] ^= mask;
    }

    [[nodiscard]] RawBp make_block(
        const std::vector<std::uint8_t>& payload, std::uint8_t level,
        std::uint8_t type, std::uint64_t phys_birth, std::uint64_t birth,
        ChecksumAlgorithm checksum, std::size_t copies = 1,
        std::uint64_t asize_override = 0) {
        std::vector<std::uint64_t> physical;
        physical.reserve(copies);
        for (std::size_t i = 0; i < copies; ++i) {
            const std::uint64_t location =
                reserve(static_cast<std::uint64_t>(payload.size()));
            write(location, payload);
            physical.push_back(location);
        }
        return encode(
            physical, payload, level, type, phys_birth, birth, checksum,
            asize_override == 0U
                ? static_cast<std::uint64_t>(payload.size())
                : asize_override);
    }

    [[nodiscard]] RawBp make_external(
        const std::vector<std::uint64_t>& physical,
        const std::vector<std::uint8_t>& checksum_payload,
        std::uint8_t level, std::uint8_t type, std::uint64_t phys_birth,
        std::uint64_t birth, ChecksumAlgorithm checksum,
        std::uint64_t asize) {
        return encode(physical, checksum_payload, level, type, phys_birth,
                      birth, checksum, asize);
    }

    void put_uberblock(std::uint32_t label, std::uint32_t slot,
                       std::uint64_t txg, const RawBp& root,
                       bool checksum_valid = true,
                       ChecksumAlgorithm checksum =
                           ChecksumAlgorithm::Sha256) {
        const std::uint64_t label_offset = label_offset_for(label);
        const std::uint64_t slot_offset =
            label_offset + vdev_audit::kUberblockRingOffset +
            static_cast<std::uint64_t>(slot) * kSlotSize;
        std::array<std::uint8_t, kSlotSize> block{};
        write_u64(block.data(), vdev_audit::kUberblockMagic, order_);
        write_u64(block.data() + 8U, 5000U, order_);
        write_u64(block.data() + 16U, txg, order_);
        write_u64(block.data() + 24U, 0x12345678ULL, order_);
        write_u64(block.data() + 32U, 1700000000ULL + txg, order_);
        std::memcpy(block.data() + 40U, root.raw.data(), root.raw.size());

        const std::size_t footer = block.size() -
                                   static_cast<std::size_t>(
                                       vdev_audit::kZioEckSize);
        write_u64(block.data() + footer, vdev_audit::kZioEckMagic, order_);
        store_checksum(block.data() + footer + 8U, block.data(), block.size(),
                       checksum, true);
        if (!checksum_valid) {
            block[footer + 8U] ^= 0x80U;
        }
        std::memcpy(bytes_.data() + static_cast<std::size_t>(slot_offset),
                    block.data(), block.size());
    }

    [[nodiscard]] std::uint64_t label_offset_for(
        std::uint32_t label) const {
        switch (label) {
            case 0:
                return 0;
            case 1:
                return vdev_audit::kLabelSize;
            case 2:
                return kImageSize - 2ULL * vdev_audit::kLabelSize;
            case 3:
                return kImageSize - vdev_audit::kLabelSize;
            default:
                throw std::runtime_error("invalid test label");
        }
    }

    void set_dva_offset(RawBp* bp, std::size_t index,
                        std::uint64_t physical) {
        if (bp == nullptr || index >= 3U ||
            physical < vdev_audit::kDataStart) {
            throw std::runtime_error("invalid DVA offset mutation");
        }
        const std::uint64_t sectors =
            (physical - vdev_audit::kDataStart) >> 9U;
        write_u64(bp->raw.data() + index * 16U + 8U, sectors, bp->order);
        if (index < bp->physical.size()) {
            bp->physical[index] = physical;
        }
    }

    void set_dva_asize(RawBp* bp, std::size_t index, std::uint64_t asize) {
        if (bp == nullptr || index >= 3U || (asize & 511U) != 0U) {
            throw std::runtime_error("invalid DVA asize mutation");
        }
        const std::uint64_t word0 =
            read_u64(bp->raw.data() + index * 16U, bp->order);
        const std::uint64_t updated =
            (word0 & ~0xffffffULL) | ((asize >> 9U) & 0xffffffULL);
        write_u64(bp->raw.data() + index * 16U, updated, bp->order);
    }

    void set_lsize(RawBp* bp, std::uint64_t lsize) {
        const std::uint64_t prop = read_u64(bp->raw.data() + 48U, bp->order);
        const std::uint64_t encoded = (lsize >> 9U) - 1ULL;
        write_u64(bp->raw.data() + 48U,
                  (prop & ~0xffffULL) | (encoded & 0xffffULL), bp->order);
    }

    void set_level(RawBp* bp, std::uint8_t level) {
        const std::uint64_t prop = read_u64(bp->raw.data() + 48U, bp->order);
        write_u64(bp->raw.data() + 48U,
                  (prop & ~(0x1fULL << 56U)) |
                      (static_cast<std::uint64_t>(level) << 56U),
                  bp->order);
    }

private:
    [[nodiscard]] RawBp encode(
        const std::vector<std::uint64_t>& physical,
        const std::vector<std::uint8_t>& checksum_payload,
        std::uint8_t level, std::uint8_t type, std::uint64_t phys_birth,
        std::uint64_t birth, ChecksumAlgorithm checksum,
        std::uint64_t asize) {
        RawBp bp;
        bp.physical = physical;
        bp.psize = static_cast<std::uint64_t>(checksum_payload.size());
        bp.asize = asize;
        bp.order = order_;
        if (bp.psize == 0U || (bp.psize & 511U) != 0U ||
            (asize & 511U) != 0U ||
            (asize >> 9U) > 0xffffffULL) {
            throw std::runtime_error("invalid test block geometry");
        }
        const std::uint8_t cksum =
            checksum == ChecksumAlgorithm::Sha256
                ? vdev_audit::kChecksumSha256
                : vdev_audit::kChecksumFletcher4;
        std::uint64_t prop = 0;
        prop |= ((bp.psize >> 9U) - 1ULL) & 0xffffULL;
        prop |= (((bp.psize >> 9U) - 1ULL) & 0xffffULL) << 16U;
        prop |= static_cast<std::uint64_t>(vdev_audit::kCompressOff)
                << 32U;
        prop |= static_cast<std::uint64_t>(cksum) << 40U;
        prop |= static_cast<std::uint64_t>(type) << 48U;
        prop |= static_cast<std::uint64_t>(level & 0x1fU) << 56U;
        if (order_ == ByteOrder::Big) {
            prop |= 1ULL << 63U;
        }
        write_u64(bp.raw.data() + 48U, prop, order_);
        for (std::size_t i = 0; i < physical.size() && i < 3U; ++i) {
            const std::uint64_t offset_sectors =
                (physical[i] - vdev_audit::kDataStart) >> 9U;
            const std::uint64_t word0 =
                ((asize >> 9U) & 0xffffffULL);
            write_u64(bp.raw.data() + i * 16U, word0, order_);
            write_u64(bp.raw.data() + i * 16U + 8U, offset_sectors,
                      order_);
        }
        std::array<std::uint8_t, 32> digest{};
        if (checksum == ChecksumAlgorithm::Sha256) {
            digest = vdev_audit::sha256(checksum_payload.data(),
                                        checksum_payload.size());
        } else {
            const auto words = vdev_audit::fletcher4(
                checksum_payload.data(), checksum_payload.size(), order_);
            for (std::size_t i = 0; i < words.size(); ++i) {
                write_u64(digest.data() + i * 8U, words[i], order_);
            }
        }
        std::memcpy(bp.raw.data() + 72U, digest.data(), digest.size());
        write_u64(bp.raw.data() + 104U, phys_birth, order_);
        write_u64(bp.raw.data() + 112U, birth, order_);
        write_u64(bp.raw.data() + 120U, 1U, order_);
        return bp;
    }

    void store_checksum(std::uint8_t* destination,
                        const std::uint8_t* payload, std::size_t size,
                        ChecksumAlgorithm algorithm, bool zero);

    std::uint64_t next_ = vdev_audit::kDataStart + 0x1000ULL;
    ByteOrder order_;
    std::vector<std::uint8_t> bytes_;
};

void ImageBuilder::store_checksum(std::uint8_t* destination,
                                  const std::uint8_t* payload,
                                  std::size_t size,
                                  ChecksumAlgorithm algorithm, bool zero) {
    if (zero) {
        std::memset(destination, 0, 32U);
    }
    if (algorithm == ChecksumAlgorithm::Sha256) {
        const auto digest = vdev_audit::sha256(payload, size);
        std::memcpy(destination, digest.data(), digest.size());
        return;
    }
    const auto words =
        vdev_audit::fletcher4(payload, size, order_);
    for (std::size_t i = 0; i < words.size(); ++i) {
        write_u64(destination + i * 8U, words[i], order_);
    }
}

struct Seed {
    ImageBuilder image;
    RawBp meta_root;
    RawBp objset_root;
};

Seed make_legal_seed(ByteOrder order = ByteOrder::Little,
                     std::size_t objset_copies = 2) {
    const auto choose = [](std::size_t index) {
        return index % 2U == 0U ? ChecksumAlgorithm::Sha256
                                : ChecksumAlgorithm::Fletcher4;
    };

    std::vector<std::uint8_t> leaf0(512, 0x11U);
    std::vector<std::uint8_t> leaf1(512, 0x22U);
    std::vector<std::uint8_t> leaf2(512, 0x33U);
    std::vector<std::uint8_t> leaf3(512, 0x44U);

    ImageBuilder image(order);
    const RawBp bp0 = image.make_block(
        leaf0, 0, 40, 110, 110, choose(0), 1);
    const RawBp bp1 = image.make_block(
        leaf1, 0, 40, 120, 120, choose(1), 1);
    const RawBp bp2 = image.make_block(
        leaf2, 0, 40, 130, 130, choose(2), 1);
    const RawBp bp3 = image.make_block(
        leaf3, 0, 40, 140, 140, choose(3), 1);

    std::vector<std::uint8_t> level1_a(512, 0U);
    std::memcpy(level1_a.data(), bp0.raw.data(), bp0.raw.size());
    std::memcpy(level1_a.data() + 128, bp1.raw.data(), bp1.raw.size());
    const RawBp indirect_a = image.make_block(
        level1_a, 1, 10, 150, 150, choose(4), 1);

    std::vector<std::uint8_t> level1_b(512, 0U);
    std::memcpy(level1_b.data(), bp2.raw.data(), bp2.raw.size());
    std::memcpy(level1_b.data() + 128, bp3.raw.data(), bp3.raw.size());
    const RawBp indirect_b = image.make_block(
        level1_b, 1, 10, 160, 160, choose(5), 1);

    std::vector<std::uint8_t> level2(512, 0U);
    std::memcpy(level2.data(), indirect_a.raw.data(),
                indirect_a.raw.size());
    std::memcpy(level2.data() + 128, indirect_b.raw.data(),
                indirect_b.raw.size());
    const RawBp meta_root = image.make_block(
        level2, 2, 10, 170, 170, choose(6), 1);

    std::vector<std::uint8_t> objset(
        static_cast<std::size_t>(kObjsetBlockSize), 0U);
    objset[0] = vdev_audit::kDmuOtDnode;
    objset[1] = 9U;
    objset[2] = 3U;
    objset[3] = 1U;
    write_u16(objset.data() + 8U, 2U, order);
    std::memcpy(objset.data() + 64U, meta_root.raw.data(),
                meta_root.raw.size());
    const RawBp objset_root = image.make_block(
        objset, 0, 0, 180, 180, choose(7), objset_copies);

    return Seed{std::move(image), meta_root, objset_root};
}

void install_versioned_uberblocks(Seed* seed) {
    for (std::uint32_t label = 0; label < 4U; ++label) {
        seed->image.put_uberblock(
            label, label, 100U + static_cast<std::uint64_t>(label) * 25U,
            seed->objset_root, true,
            label % 2U == 0U ? ChecksumAlgorithm::Sha256
                             : ChecksumAlgorithm::Fletcher4);
    }
    seed->image.put_uberblock(
        2, 7, 200U, seed->objset_root, true,
        ChecksumAlgorithm::Sha256);
}

void install_single_active(Seed* seed, std::uint64_t txg = 200U) {
    seed->image.put_uberblock(
        2, 7, txg, seed->objset_root, true,
        ChecksumAlgorithm::Sha256);
}

bool has_code(const vdev_audit::AuditReport& report, FindingCode code) {
    return std::any_of(
        report.findings.begin(), report.findings.end(),
        [code](const vdev_audit::Finding& finding) {
            return finding.code == code;
        });
}

void dump_on_failure(const vdev_audit::AuditReport& report,
                     const std::string& test_name) {
    if (report.ok || report.findings.empty()) {
        return;
    }
    std::cerr << "  findings for " << test_name << ":\n";
    for (const auto& finding : report.findings) {
        std::cerr << "    " << vdev_audit::to_string(finding.severity)
                  << " " << vdev_audit::to_string(finding.code) << ": "
                  << finding.message << '\n';
    }
}

void test_checksum_vectors() {
    const std::string empty =
        "e3b0c44298fc1c149afbf4c8996fb924"
        "27ae41e4649b934ca495991b7852b855";
    const std::string abc =
        "ba7816bf8f01cfea414140de5dae2223"
        "b00361a396177a9cb410ff61f20015ad";
    const auto empty_digest = vdev_audit::sha256("", 0);
    const auto abc_digest = vdev_audit::sha256("abc", 3);
    check(hex_bytes(empty_digest.data(), empty_digest.size()) == empty,
          "SHA-256 empty vector");
    check(hex_bytes(abc_digest.data(), abc_digest.size()) == abc,
          "SHA-256 abc vector");

    const std::uint8_t words[] = {1U, 0U, 0U, 0U,
                                  2U, 0U, 0U, 0U};
    const auto fletcher =
        vdev_audit::fletcher4(words, sizeof(words), ByteOrder::Little);
    check(fletcher[0] == 3U && fletcher[1] == 4U &&
              fletcher[2] == 5U && fletcher[3] == 6U,
          "Fletcher-4 basic vector");
}

void test_legal_little_endian() {
    Seed seed = make_legal_seed();
    install_versioned_uberblocks(&seed);
    const auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "legal_little_endian");
    check(report.ok, "legal little-endian image passes");
    check(report.active_uberblock.has_value(),
          "legal image selects active uberblock");
    if (report.active_uberblock.has_value()) {
        check(report.active_uberblock->txg == 200U,
              "legal image elects highest txg");
        check(report.active_uberblock->byte_order == ByteOrder::Little,
              "legal image detects little-endian");
    }
    check(report.mos.indirect_blocks >= 3U,
          "legal image traverses multiple MOS indirect levels");
    check(report.mos.data_blocks >= 4U,
          "legal image reaches all MOS leaf blocks");
    check(report.mos.copies_verified >= 2U,
          "legal image verifies DVA copies");
    check(report.labels[0].valid_slots >= 1U &&
              report.labels[3].valid_slots >= 1U,
          "legal image scans all four label rings");
}

void test_legal_big_endian() {
    Seed seed = make_legal_seed(ByteOrder::Big);
    install_versioned_uberblocks(&seed);
    const auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "legal_big_endian");
    check(report.ok, "legal big-endian image passes");
    check(report.active_uberblock.has_value() &&
              report.active_uberblock->byte_order == ByteOrder::Big,
          "big-endian uberblock magic is auto-detected");
}

void test_audit_file_interface() {
    const char* tmpdir = std::getenv("TMPDIR");
    if (tmpdir == nullptr || tmpdir[0] == '\0') {
        return;
    }
    Seed seed = make_legal_seed();
    install_versioned_uberblocks(&seed);
    const std::string path =
        std::string(tmpdir) + "/vdev_audit_unit_image.bin";
    {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        check(static_cast<bool>(stream), "temporary image opens for write");
        if (stream) {
            stream.write(
                reinterpret_cast<const char*>(seed.image.data()),
                static_cast<std::streamsize>(seed.image.size()));
        }
        check(static_cast<bool>(stream), "temporary image writes");
    }
    const auto report = vdev_audit::audit_file(path);
    std::remove(path.c_str());
    dump_on_failure(report, "audit_file_interface");
    check(report.ok, "audit_file reads and audits an image file");
}

void test_forged_high_txg() {
    Seed seed = make_legal_seed();
    install_versioned_uberblocks(&seed);
    seed.image.put_uberblock(
        3, 20, 999U, seed.objset_root, false,
        ChecksumAlgorithm::Sha256);
    const auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "forged_high_txg");
    check(!report.ok, "forged high-txg uberblock fails the audit");
    check(report.active_uberblock.has_value() &&
              report.active_uberblock->txg == 200U,
          "forged high-txg uberblock does not replace active txg");
    check(has_code(report, FindingCode::ForgedHighTxgUberblock),
          "forged high-txg finding is emitted");
    check(!report.forged_uberblocks.empty() &&
              report.forged_uberblocks[0].txg == 999U,
          "forged uberblock is recorded with its attacker txg");
}

void test_dva_outside_image() {
    Seed seed = make_legal_seed();
    RawBp damaged = seed.objset_root;
    seed.image.set_dva_offset(&damaged, 0, kImageSize + 0x1000ULL);
    seed.objset_root = damaged;
    install_single_active(&seed);
    const auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "dva_outside_image");
    check(!report.ok, "out-of-image DVA fails the audit");
    check(has_code(report, FindingCode::DvaOutsideImage),
          "out-of-image DVA finding is emitted");
}

void test_dva_overlaps_label() {
    Seed seed = make_legal_seed();
    RawBp damaged = seed.objset_root;
    seed.image.set_dva_offset(
        &damaged, 0, kImageSize - vdev_audit::kLabelSize);
    seed.objset_root = damaged;
    install_single_active(&seed);
    const auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "dva_overlaps_label");
    check(!report.ok, "DVA overlapping a tail label fails the audit");
    check(has_code(report, FindingCode::DvaOverlapsLabel),
          "tail-label overlap finding is emitted");
}

void test_replica_mismatch() {
    Seed seed = make_legal_seed(ByteOrder::Little, 2);
    seed.image.flip(seed.objset_root.physical[1], 32U, 0x20U);
    install_single_active(&seed);
    const auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "replica_mismatch");
    check(!report.ok, "divergent DVA replicas fail the audit");
    check(has_code(report, FindingCode::DvaReplicaMismatch),
          "DVA replica mismatch finding is emitted");
    check(has_code(report, FindingCode::BlockChecksumMismatch),
          "corrupt replica is also caught by blk_cksum");
}

void test_pointer_loop() {
    ImageBuilder image;
    const std::uint64_t self_physical = image.reserve(512);
    std::vector<std::uint8_t> dummy(512, 0x5aU);
    const RawBp self_child = image.make_external(
        {self_physical}, dummy, 0, 40, 100, 100,
        ChecksumAlgorithm::Sha256, 512);

    std::vector<std::uint8_t> indirect(512, 0U);
    std::memcpy(indirect.data(), self_child.raw.data(),
                self_child.raw.size());
    image.write(self_physical, indirect);
    const RawBp root = image.make_external(
        {self_physical}, indirect, 1, 10, 100, 100,
        ChecksumAlgorithm::Sha256, 512);

    std::vector<std::uint8_t> objset(
        static_cast<std::size_t>(kObjsetBlockSize), 0U);
    objset[0] = vdev_audit::kDmuOtDnode;
    objset[1] = 9U;
    objset[2] = 2U;
    objset[3] = 1U;
    std::memcpy(objset.data() + 64U, root.raw.data(), root.raw.size());
    const RawBp objset_root = image.make_block(
        objset, 0, 0, 110, 110, ChecksumAlgorithm::Sha256, 1);
    image.put_uberblock(2, 3, 200, objset_root, true,
                        ChecksumAlgorithm::Sha256);

    const auto report = vdev_audit::audit(image.data(), image.size());
    dump_on_failure(report, "pointer_loop");
    check(!report.ok, "self-referential MOS pointer fails the audit");
    check(has_code(report, FindingCode::PointerLoop),
          "pointer-loop finding is emitted");
}

void test_birth_txg_inversion() {
    ImageBuilder image;
    const std::vector<std::uint8_t> leaf(512, 0x77U);
    const RawBp child = image.make_block(
        leaf, 0, 40, 200, 200, ChecksumAlgorithm::Sha256, 1);
    std::vector<std::uint8_t> indirect(512, 0U);
    std::memcpy(indirect.data(), child.raw.data(), child.raw.size());
    const RawBp root = image.make_block(
        indirect, 1, 10, 50, 50, ChecksumAlgorithm::Fletcher4, 1);

    std::vector<std::uint8_t> objset(
        static_cast<std::size_t>(kObjsetBlockSize), 0U);
    objset[0] = vdev_audit::kDmuOtDnode;
    objset[1] = 9U;
    objset[2] = 2U;
    objset[3] = 1U;
    std::memcpy(objset.data() + 64U, root.raw.data(), root.raw.size());
    const RawBp objset_root = image.make_block(
        objset, 0, 0, 60, 60, ChecksumAlgorithm::Sha256, 1);
    image.put_uberblock(2, 4, 200, objset_root, true,
                        ChecksumAlgorithm::Sha256);

    const auto report = vdev_audit::audit(image.data(), image.size());
    dump_on_failure(report, "birth_txg_inversion");
    check(!report.ok, "child birth newer than parent fails the audit");
    check(has_code(report, FindingCode::TxgOrderViolation),
          "TXG order violation finding is emitted");
}

void test_cross_node_overlap() {
    ImageBuilder image;
    const std::uint64_t shared_physical = image.reserve(1024);
    std::vector<std::uint8_t> first(512, 0x31U);
    std::vector<std::uint8_t> second(512, 0x32U);
    image.write(shared_physical, first);
    image.write(shared_physical + 512U, second);

    std::vector<std::uint8_t> combined = first;
    combined.insert(combined.end(), second.begin(), second.end());
    const RawBp child_a = image.make_external(
        {shared_physical}, combined, 0, 40, 100, 100,
        ChecksumAlgorithm::Sha256, 1024);
    const RawBp child_b = image.make_external(
        {shared_physical + 512U}, second, 0, 40, 110, 110,
        ChecksumAlgorithm::Fletcher4, 512);

    std::vector<std::uint8_t> indirect(512, 0U);
    std::memcpy(indirect.data(), child_a.raw.data(), child_a.raw.size());
    std::memcpy(indirect.data() + 128, child_b.raw.data(),
                child_b.raw.size());
    const RawBp root = image.make_block(
        indirect, 1, 10, 120, 120, ChecksumAlgorithm::Sha256, 1);

    std::vector<std::uint8_t> objset(
        static_cast<std::size_t>(kObjsetBlockSize), 0U);
    objset[0] = vdev_audit::kDmuOtDnode;
    objset[1] = 9U;
    objset[2] = 2U;
    objset[3] = 1U;
    std::memcpy(objset.data() + 64U, root.raw.data(), root.raw.size());
    const RawBp objset_root = image.make_block(
        objset, 0, 0, 130, 130, ChecksumAlgorithm::Sha256, 1);
    image.put_uberblock(2, 5, 200, objset_root, true,
                        ChecksumAlgorithm::Sha256);

    const auto report = vdev_audit::audit(image.data(), image.size());
    dump_on_failure(report, "cross_node_overlap");
    check(!report.ok, "overlapping sibling MOS ranges fail the audit");
    check(has_code(report, FindingCode::PhysicalRangeOverlap),
          "physical range overlap finding is emitted");
}

void test_psize_and_lsize_geometry() {
    Seed seed = make_legal_seed();
    RawBp too_small = seed.objset_root;
    seed.image.set_dva_asize(&too_small, 0, 512U);
    seed.objset_root = too_small;
    install_single_active(&seed);
    auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "psize_exceeds_asize");
    check(!report.ok && has_code(report, FindingCode::PsizeExceedsAsize),
          "psize greater than asize is rejected");

    Seed second = make_legal_seed();
    RawBp bad_lsize = second.objset_root;
    second.image.set_lsize(&bad_lsize, 512U);
    second.objset_root = bad_lsize;
    install_single_active(&second);
    report = vdev_audit::audit(second.image.data(), second.image.size());
    dump_on_failure(report, "lsize_psize_mismatch");
    check(!report.ok &&
              has_code(report, FindingCode::LsizePsizeMismatch),
          "uncompressed lsize/psize mismatch is rejected");
}

void test_invalid_dnode() {
    Seed seed = make_legal_seed();
    const auto payload_size = static_cast<std::size_t>(
        seed.objset_root.psize);
    std::vector<std::uint8_t> objset(payload_size, 0U);
    objset[0] = 11U;
    objset[1] = 9U;
    objset[2] = 3U;
    objset[3] = 1U;
    std::memcpy(objset.data() + 64U, seed.meta_root.raw.data(),
                seed.meta_root.raw.size());
    seed.objset_root = seed.image.make_block(
        objset, 0, 0, 180, 180, ChecksumAlgorithm::Sha256, 1);
    install_single_active(&seed);
    const auto report =
        vdev_audit::audit(seed.image.data(), seed.image.size());
    dump_on_failure(report, "invalid_dnode");
    check(!report.ok && has_code(report, FindingCode::InvalidDnodeType),
          "non-DMU_OT_DNODE os_meta_dnode is rejected");
}

}  // namespace

int main() {
    test_checksum_vectors();
    test_legal_little_endian();
    test_legal_big_endian();
    test_audit_file_interface();
    test_forged_high_txg();
    test_dva_outside_image();
    test_dva_overlaps_label();
    test_replica_mismatch();
    test_pointer_loop();
    test_birth_txg_inversion();
    test_cross_node_overlap();
    test_psize_and_lsize_geometry();
    test_invalid_dnode();

    if (g_failures != 0) {
        std::cerr << g_failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all vdev audit tests passed\n";
    return 0;
}
