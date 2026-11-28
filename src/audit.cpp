#include "pgp/audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace pgp {
namespace {

bool is_weak_cipher(std::uint8_t algorithm) noexcept {
    return algorithm <= 4U;
}

bool is_weak_hash(std::uint8_t algorithm) noexcept {
    return algorithm == 0U || algorithm == 1U;
}

bool is_valid_aead_cipher(std::uint8_t algorithm) noexcept {
    return algorithm >= 7U && algorithm <= 13U;
}

bool is_valid_aead_mode(std::uint8_t mode) noexcept {
    return mode >= 1U && mode <= 3U;
}

bool is_cleartext_content(PacketTag tag) noexcept {
    return tag == PacketTag::Signature ||
           tag == PacketTag::OnePassSignature ||
           tag == PacketTag::CompressedData ||
           tag == PacketTag::LiteralData || tag == PacketTag::UserId ||
           tag == PacketTag::UserAttribute;
}

void add_finding(AuditReport& report, ErrorCode code, std::size_t packet_index,
                 std::size_t offset, std::string message) {
    report.findings.push_back(
        AuditFinding{code, packet_index, offset, std::move(message)});
}

class BitReader {
public:
    explicit BitReader(ByteView input) : input_(input), total_bits_(input.size * 8U) {}

    bool read_bits(unsigned int count, std::uint32_t& value) noexcept {
        if (count > 24U || bit_position_ > total_bits_ ||
            count > total_bits_ - bit_position_) {
            return false;
        }
        value = 0;
        for (unsigned int i = 0; i < count; ++i) {
            const std::size_t byte_index = bit_position_ >> 3U;
            const unsigned int bit_index =
                static_cast<unsigned int>(bit_position_ & 7U);
            const std::uint8_t bit =
                static_cast<std::uint8_t>((input_.data[byte_index] >> bit_index) & 1U);
            value |= static_cast<std::uint32_t>(bit) << i;
            ++bit_position_;
        }
        return true;
    }

    void align_to_byte() noexcept {
        bit_position_ = (bit_position_ + 7U) & ~std::size_t{7U};
    }

    [[nodiscard]] std::size_t consumed_bytes() const noexcept {
        return (bit_position_ + 7U) / 8U;
    }

    [[nodiscard]] std::size_t total_bytes() const noexcept { return input_.size; }

private:
    ByteView input_;
    std::size_t total_bits_ = 0;
    std::size_t bit_position_ = 0;
};

class Huffman {
public:
    bool build(const std::vector<std::uint8_t>& lengths, bool allow_empty) {
        counts_.fill(0);
        first_code_.fill(0);
        first_symbol_.fill(0);
        symbols_.clear();

        std::size_t symbol_count = 0;
        for (std::uint8_t length : lengths) {
            if (length > 15U) {
                return false;
            }
            if (length != 0U) {
                ++counts_[length];
                ++symbol_count;
            }
        }
        if (symbol_count == 0U) {
            return allow_empty;
        }

        int left = 1;
        for (std::size_t bits = 1U; bits < counts_.size(); ++bits) {
            left = (left << 1) - static_cast<int>(counts_[bits]);
            if (left < 0) {
                return false;
            }
        }

        symbols_.reserve(symbol_count);
        std::uint16_t code = 0;
        std::uint16_t symbol_index = 0;
        for (std::size_t bits = 1U; bits < counts_.size(); ++bits) {
            code = static_cast<std::uint16_t>(
                (static_cast<std::uint32_t>(code) +
                 static_cast<std::uint32_t>(counts_[bits - 1U]))
                << 1U);
            first_code_[bits] = code;
            first_symbol_[bits] = symbol_index;
            for (std::size_t symbol = 0; symbol < lengths.size(); ++symbol) {
                if (lengths[symbol] == bits) {
                    symbols_.push_back(static_cast<std::uint16_t>(symbol));
                }
            }
            symbol_index = static_cast<std::uint16_t>(
                static_cast<std::uint32_t>(symbol_index) + counts_[bits]);
        }
        return true;
    }

    bool decode(BitReader& reader, std::uint16_t& symbol) const noexcept {
        if (symbols_.empty()) {
            return false;
        }
        std::uint16_t code = 0;
        for (std::size_t bits = 1U; bits < counts_.size(); ++bits) {
            std::uint32_t bit = 0;
            if (!reader.read_bits(1U, bit)) {
                return false;
            }
            code = static_cast<std::uint16_t>(
                (static_cast<std::uint32_t>(code) << 1U) | bit);
            if (counts_[bits] == 0U || code < first_code_[bits]) {
                continue;
            }
            const std::uint16_t delta =
                static_cast<std::uint16_t>(code - first_code_[bits]);
            if (delta < counts_[bits]) {
                const std::size_t index =
                    static_cast<std::size_t>(first_symbol_[bits]) + delta;
                if (index >= symbols_.size()) {
                    return false;
                }
                symbol = symbols_[index];
                return true;
            }
        }
        return false;
    }

private:
    std::array<std::uint16_t, 16> counts_{};
    std::array<std::uint16_t, 16> first_code_{};
    std::array<std::uint16_t, 16> first_symbol_{};
    std::vector<std::uint16_t> symbols_;
};

bool append_output_byte(Bytes& output, std::uint64_t maximum,
                        std::uint8_t value, Error& error) {
    if (static_cast<std::uint64_t>(output.size()) >= maximum) {
        error = make_error(ErrorCode::CompressedDataLimitExceeded, 0,
                           "decompressed data exceeds configured limit");
        return false;
    }
    output.push_back(value);
    return true;
}

constexpr std::array<std::uint16_t, 29> kLengthBase{
    3,   4,   5,   6,   7,   8,   9,   10,  11,  13,
    15,  17,  19,  23,  27,  31,  35,  43,  51,  59,
    67,  83,  99,  115, 131, 163, 195, 227, 258};

constexpr std::array<std::uint8_t, 29> kLengthExtra{
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};

constexpr std::array<std::uint16_t, 30> kDistanceBase{
    1,    2,    3,    4,    5,    7,    9,     13,    17,    25,
    33,   49,   65,   97,   129,  193,  257,   385,   513,   769,
    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

constexpr std::array<std::uint8_t, 30> kDistanceExtra{
    0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool inflate_block(BitReader& reader, const Huffman& literal_tree,
                   const Huffman& distance_tree, std::uint64_t maximum,
                   Bytes& output, Error& error) {
    for (;;) {
        std::uint16_t literal = 0;
        if (!literal_tree.decode(reader, literal)) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "invalid DEFLATE literal/length symbol");
            return false;
        }
        if (literal < 256U) {
            if (!append_output_byte(output, maximum,
                                    static_cast<std::uint8_t>(literal), error)) {
                return false;
            }
            continue;
        }
        if (literal == 256U) {
            return true;
        }
        if (literal > 285U) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "reserved DEFLATE length symbol");
            return false;
        }

        const std::size_t length_index =
            static_cast<std::size_t>(literal - 257U);
        std::uint32_t extra = 0;
        if (kLengthExtra[length_index] != 0U &&
            !reader.read_bits(kLengthExtra[length_index], extra)) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "truncated DEFLATE length extra bits");
            return false;
        }
        const std::uint32_t length =
            static_cast<std::uint32_t>(kLengthBase[length_index]) + extra;

        std::uint16_t distance_symbol = 0;
        if (!distance_tree.decode(reader, distance_symbol) ||
            distance_symbol >= 30U) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "invalid DEFLATE distance symbol");
            return false;
        }
        extra = 0;
        if (kDistanceExtra[distance_symbol] != 0U &&
            !reader.read_bits(kDistanceExtra[distance_symbol], extra)) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "truncated DEFLATE distance extra bits");
            return false;
        }
        const std::uint32_t distance =
            static_cast<std::uint32_t>(kDistanceBase[distance_symbol]) + extra;
        if (distance == 0U ||
            static_cast<std::uint64_t>(distance) > output.size()) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "DEFLATE back-reference exceeds output window");
            return false;
        }
        if (static_cast<std::uint64_t>(output.size()) + length > maximum) {
            error = make_error(ErrorCode::CompressedDataLimitExceeded, 0,
                               "decompressed data exceeds configured limit");
            return false;
        }
        for (std::uint32_t i = 0; i < length; ++i) {
            const std::size_t source =
                output.size() - static_cast<std::size_t>(distance);
            const std::uint8_t value = output[source];
            output.push_back(value);
        }
    }
}

bool inflate_stored_block(BitReader& reader, std::uint64_t maximum,
                          Bytes& output, Error& error) {
    reader.align_to_byte();
    std::uint32_t length = 0;
    std::uint32_t complement = 0;
    if (!reader.read_bits(16U, length) ||
        !reader.read_bits(16U, complement)) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "truncated DEFLATE stored block");
        return false;
    }
    if ((length ^ 0xFFFFU) != complement) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "invalid DEFLATE stored block length");
        return false;
    }
    if (static_cast<std::uint64_t>(output.size()) + length > maximum) {
        error = make_error(ErrorCode::CompressedDataLimitExceeded, 0,
                           "decompressed data exceeds configured limit");
        return false;
    }
    for (std::uint32_t i = 0; i < length; ++i) {
        std::uint32_t value = 0;
        if (!reader.read_bits(8U, value)) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "truncated DEFLATE stored block data");
            return false;
        }
        output.push_back(static_cast<std::uint8_t>(value));
    }
    return true;
}

bool build_fixed_trees(Huffman& literal_tree, Huffman& distance_tree) {
    std::vector<std::uint8_t> literal_lengths(288);
    for (std::size_t i = 0; i < 144U; ++i) {
        literal_lengths[i] = 8U;
    }
    for (std::size_t i = 144U; i < 256U; ++i) {
        literal_lengths[i] = 9U;
    }
    for (std::size_t i = 256U; i < 280U; ++i) {
        literal_lengths[i] = 7U;
    }
    for (std::size_t i = 280U; i < 288U; ++i) {
        literal_lengths[i] = 8U;
    }
    std::vector<std::uint8_t> distance_lengths(32, 5U);
    return literal_tree.build(literal_lengths, false) &&
           distance_tree.build(distance_lengths, false);
}

bool build_dynamic_trees(BitReader& reader, Huffman& literal_tree,
                         Huffman& distance_tree, Error& error) {
    std::uint32_t hlit_value = 0;
    std::uint32_t hdist_value = 0;
    std::uint32_t hclen_value = 0;
    if (!reader.read_bits(5U, hlit_value) ||
        !reader.read_bits(5U, hdist_value) ||
        !reader.read_bits(4U, hclen_value)) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "truncated DEFLATE dynamic header");
        return false;
    }
    const std::size_t literal_count = static_cast<std::size_t>(hlit_value) + 257U;
    const std::size_t distance_count =
        static_cast<std::size_t>(hdist_value) + 1U;
    const std::size_t code_length_count =
        static_cast<std::size_t>(hclen_value) + 4U;

    static constexpr std::array<std::uint8_t, 19> kCodeLengthOrder{
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::vector<std::uint8_t> code_length_lengths(19, 0U);
    for (std::size_t i = 0; i < code_length_count; ++i) {
        std::uint32_t value = 0;
        if (!reader.read_bits(3U, value)) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "truncated DEFLATE code-length tree");
            return false;
        }
        code_length_lengths[kCodeLengthOrder[i]] =
            static_cast<std::uint8_t>(value);
    }

    Huffman code_length_tree;
    if (!code_length_tree.build(code_length_lengths, false)) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "invalid DEFLATE code-length tree");
        return false;
    }

    std::vector<std::uint8_t> lengths(literal_count + distance_count, 0U);
    std::size_t index = 0;
    while (index < lengths.size()) {
        std::uint16_t symbol = 0;
        if (!code_length_tree.decode(reader, symbol)) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "invalid DEFLATE code-length symbol");
            return false;
        }
        if (symbol <= 15U) {
            lengths[index] = static_cast<std::uint8_t>(symbol);
            ++index;
            continue;
        }

        std::size_t repeat = 0;
        std::uint8_t repeated_value = 0;
        std::uint32_t extra = 0;
        if (symbol == 16U) {
            if (index == 0U || !reader.read_bits(2U, extra)) {
                error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                                   "invalid DEFLATE repeat-previous code");
                return false;
            }
            repeat = static_cast<std::size_t>(extra) + 3U;
            repeated_value = lengths[index - 1U];
        } else if (symbol == 17U) {
            if (!reader.read_bits(3U, extra)) {
                error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                                   "truncated DEFLATE zero repeat");
                return false;
            }
            repeat = static_cast<std::size_t>(extra) + 3U;
        } else if (symbol == 18U) {
            if (!reader.read_bits(7U, extra)) {
                error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                                   "truncated DEFLATE long zero repeat");
                return false;
            }
            repeat = static_cast<std::size_t>(extra) + 11U;
        } else {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "invalid DEFLATE repeat symbol");
            return false;
        }
        if (repeat > lengths.size() - index) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "DEFLATE repeat exceeds code-length array");
            return false;
        }
        for (std::size_t i = 0; i < repeat; ++i) {
            lengths[index] = repeated_value;
            ++index;
        }
    }

    std::vector<std::uint8_t> literal_lengths(
        lengths.begin(), lengths.begin() + static_cast<std::ptrdiff_t>(literal_count));
    std::vector<std::uint8_t> distance_lengths(
        lengths.begin() + static_cast<std::ptrdiff_t>(literal_count), lengths.end());
    if (!literal_tree.build(literal_lengths, false) ||
        !distance_tree.build(distance_lengths, true)) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "invalid DEFLATE literal or distance tree");
        return false;
    }
    return true;
}

bool inflate_raw(ByteView input, std::uint64_t maximum, Bytes& output,
                 Error& error) {
    output.clear();
    const std::uint64_t reserve_size =
        std::min<std::uint64_t>(maximum, 64U * 1024U);
    output.reserve(static_cast<std::size_t>(reserve_size));
    BitReader reader(input);
    bool final_block = false;

    while (!final_block) {
        std::uint32_t final_value = 0;
        std::uint32_t block_type = 0;
        if (!reader.read_bits(1U, final_value) ||
            !reader.read_bits(2U, block_type)) {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "truncated DEFLATE block header");
            return false;
        }
        final_block = final_value != 0U;

        if (block_type == 0U) {
            if (!inflate_stored_block(reader, maximum, output, error)) {
                return false;
            }
            continue;
        }

        Huffman literal_tree;
        Huffman distance_tree;
        if (block_type == 1U) {
            if (!build_fixed_trees(literal_tree, distance_tree)) {
                error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                                   "failed to build fixed DEFLATE trees");
                return false;
            }
        } else if (block_type == 2U) {
            if (!build_dynamic_trees(reader, literal_tree, distance_tree,
                                     error)) {
                return false;
            }
        } else {
            error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                               "reserved DEFLATE block type");
            return false;
        }

        if (!inflate_block(reader, literal_tree, distance_tree, maximum,
                           output, error)) {
            return false;
        }
    }

    if (reader.consumed_bytes() != reader.total_bytes()) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "trailing bytes after DEFLATE stream");
        return false;
    }
    return true;
}

std::uint32_t adler32(ByteView input) noexcept {
    constexpr std::uint32_t kModulus = 65521U;
    std::uint32_t first = 1;
    std::uint32_t second = 0;
    for (std::size_t i = 0; i < input.size; ++i) {
        first = (first + input.data[i]) % kModulus;
        second = (second + first) % kModulus;
    }
    return (second << 16U) | first;
}

bool inflate_zlib(ByteView input, std::uint64_t maximum, Bytes& output,
                  Error& error) {
    if (input.size < 6U) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "truncated ZLIB stream");
        return false;
    }
    const std::uint8_t cmf = input[0];
    const std::uint8_t flg = input[1];
    const std::uint32_t header =
        (static_cast<std::uint32_t>(cmf) << 8U) |
        static_cast<std::uint32_t>(flg);
    if ((cmf & 0x0FU) != 8U || (cmf >> 4U) > 7U ||
        (header % 31U) != 0U || (flg & 0x20U) != 0U) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "invalid ZLIB header");
        return false;
    }

    const std::size_t raw_size = input.size - 6U;
    if (!inflate_raw(ByteView(input.data + 2U, raw_size), maximum, output,
                     error)) {
        return false;
    }
    const std::uint8_t* trailer = input.data + input.size - 4U;
    const std::uint32_t expected =
        (static_cast<std::uint32_t>(trailer[0]) << 24U) |
        (static_cast<std::uint32_t>(trailer[1]) << 16U) |
        (static_cast<std::uint32_t>(trailer[2]) << 8U) |
        static_cast<std::uint32_t>(trailer[3]);
    if (adler32(ByteView(output.data(), output.size())) != expected) {
        error = make_error(ErrorCode::CompressedDataCorrupt, 0,
                           "ZLIB Adler-32 checksum mismatch");
        return false;
    }
    return true;
}

struct AuditContext {
    const AuditOptions& options;
    AuditReport& report;
    std::size_t top_packet_index = 0;
    std::size_t literal_count = 0;
    std::size_t decompressed_total = 0;
    bool has_encryption = false;
    bool has_cleartext = false;
    std::size_t encryption_offset = 0;
    std::size_t cleartext_offset = 0;
};

void add_finding(AuditContext& context, ErrorCode code, std::size_t offset,
                 std::string message) {
    add_finding(context.report, code, context.top_packet_index, offset,
                std::move(message));
}

void mark_cleartext(AuditContext& context, std::size_t offset) {
    if (!context.has_cleartext) {
        context.has_cleartext = true;
        context.cleartext_offset = offset;
    }
}

void mark_encryption(AuditContext& context, std::size_t offset) {
    if (!context.has_encryption) {
        context.has_encryption = true;
        context.encryption_offset = offset;
    }
}

void audit_weak_algorithms(const Packet& packet, AuditContext& context) {
    if (!context.options.reject_weak_algorithms) {
        return;
    }
    if (packet.tag == PacketTag::SymmetricKeyEncryptedSessionKey) {
        if (packet.body.size() < 2U) {
            add_finding(context, ErrorCode::MalformedPacketBody,
                        packet.stream_offset,
                        "truncated symmetric-key encrypted session key packet");
            return;
        }
        if (is_weak_cipher(packet.body[1])) {
            add_finding(context, ErrorCode::WEAK_CIPHER_ALGORITHM,
                        packet.stream_offset,
                        "deprecated symmetric cipher in SKESK packet");
        }
        if (packet.body.size() >= 4U) {
            const std::uint8_t s2k_type = packet.body[2];
            if ((s2k_type == 0U || s2k_type == 1U || s2k_type == 3U) &&
                is_weak_hash(packet.body[3])) {
                add_finding(context, ErrorCode::WEAK_HASH_ALGORITHM,
                            packet.stream_offset,
                            "deprecated S2K hash algorithm in SKESK packet");
            }
        }
    } else if (packet.tag == PacketTag::Signature) {
        if (packet.body.size() < 4U) {
            add_finding(context, ErrorCode::InvalidSignaturePacket,
                        packet.stream_offset, "truncated signature packet");
            return;
        }
        std::size_t hash_offset = 3U;
        if (packet.body[0] == 3U &&
            packet.body.size() < 17U) {
            return;
        }
        if (packet.body[0] == 3U) {
            hash_offset = 16U;
        }
        if (packet.body.size() > hash_offset &&
            is_weak_hash(packet.body[hash_offset])) {
            add_finding(context, ErrorCode::WEAK_HASH_ALGORITHM,
                        packet.stream_offset,
                        "deprecated hash algorithm in signature packet");
        }
    } else if (packet.tag == PacketTag::OnePassSignature) {
        if (packet.body.size() < 3U) {
            add_finding(context, ErrorCode::MalformedPacketBody,
                        packet.stream_offset,
                        "truncated one-pass signature packet");
            return;
        }
        if (is_weak_hash(packet.body[2])) {
            add_finding(context, ErrorCode::WEAK_HASH_ALGORITHM,
                        packet.stream_offset,
                        "deprecated hash algorithm in one-pass signature packet");
        }
    }
}

void validate_aead_fields(std::uint8_t version, std::uint8_t cipher,
                          std::uint8_t mode, std::uint8_t chunk_size,
                          std::size_t offset, AuditContext& context) {
    if (version == 1U) {
        if (is_weak_cipher(cipher) &&
            context.options.reject_weak_algorithms) {
            add_finding(context, ErrorCode::WEAK_CIPHER_ALGORITHM, offset,
                        "deprecated cipher in AEAD packet");
        } else if (!is_valid_aead_cipher(cipher)) {
            add_finding(context, ErrorCode::SEIPD_V2_INVALID_CIPHER, offset,
                        "invalid AEAD cipher algorithm");
        }
    } else {
        add_finding(context, ErrorCode::SEIPD_INVALID_VERSION, offset,
                    "unsupported AEAD packet version");
        return;
    }
    if (!is_valid_aead_mode(mode)) {
        add_finding(context, ErrorCode::SEIPD_V2_INVALID_AEAD, offset,
                    "invalid AEAD mode");
    }
    if (chunk_size > 56U) {
        add_finding(context, ErrorCode::SEIPD_V2_INVALID_CHUNK_SIZE, offset,
                    "AEAD chunk-size exponent exceeds 56");
    }
}

void audit_encryption_packet(const Packet& packet, AuditContext& context) {
    if (packet.tag == PacketTag::SymmetricallyEncryptedData) {
        mark_encryption(context, packet.stream_offset);
        add_finding(context, ErrorCode::EFAIL_UNAUTHENTICATED_SED,
                    packet.stream_offset,
                    "Tag 9 SED has no MDC and is vulnerable to EFAIL");
        return;
    }
    if (packet.tag == PacketTag::SymmetricallyEncryptedIntegrityProtectedData) {
        mark_encryption(context, packet.stream_offset);
        if (packet.body.empty()) {
            add_finding(context, ErrorCode::SEIPD_MALFORMED,
                        packet.stream_offset, "empty SEIPD packet");
            return;
        }
        const std::uint8_t version = packet.body[0];
        if (version == 1U) {
            return;
        }
        if (version != 2U) {
            add_finding(context, ErrorCode::SEIPD_INVALID_VERSION,
                        packet.stream_offset,
                        "SEIPD version must be 1 (MDC) or 2 (AEAD)");
            return;
        }
        if (packet.body.size() < 4U) {
            add_finding(context, ErrorCode::SEIPD_MALFORMED,
                        packet.stream_offset,
                        "truncated SEIPD v2 algorithm header");
            return;
        }
        const std::uint8_t cipher = packet.body[1];
        const std::uint8_t mode = packet.body[2];
        const std::uint8_t chunk_size = packet.body[3];
        if (is_weak_cipher(cipher) &&
            context.options.reject_weak_algorithms) {
            add_finding(context, ErrorCode::WEAK_CIPHER_ALGORITHM,
                        packet.stream_offset,
                        "deprecated cipher in SEIPD v2 packet");
        } else if (!is_valid_aead_cipher(cipher)) {
            add_finding(context, ErrorCode::SEIPD_V2_INVALID_CIPHER,
                        packet.stream_offset,
                        "invalid SEIPD v2 cipher algorithm");
        }
        if (!is_valid_aead_mode(mode)) {
            add_finding(context, ErrorCode::SEIPD_V2_INVALID_AEAD,
                        packet.stream_offset, "invalid SEIPD v2 AEAD mode");
        }
        if (chunk_size > 56U) {
            add_finding(context, ErrorCode::SEIPD_V2_INVALID_CHUNK_SIZE,
                        packet.stream_offset,
                        "SEIPD v2 chunk-size exponent exceeds 56");
        }
        return;
    }
    if (packet.tag == PacketTag::AeadEncryptedData) {
        mark_encryption(context, packet.stream_offset);
        if (packet.body.size() < 4U) {
            add_finding(context, ErrorCode::SEIPD_MALFORMED,
                        packet.stream_offset,
                        "truncated AEAD encrypted data packet");
            return;
        }
        validate_aead_fields(packet.body[0], packet.body[1], packet.body[2],
                             packet.body[3], packet.stream_offset, context);
    }
}

bool decompress_packet(const Packet& packet, std::uint64_t remaining_budget,
                       Bytes& output, Error& error) {
    if (packet.body.empty()) {
        error = make_error(ErrorCode::CompressedDataCorrupt,
                           packet.stream_offset,
                           "compressed packet has no algorithm octet");
        return false;
    }
    const std::uint8_t algorithm = packet.body[0];
    const ByteView payload(packet.body.data() + 1U, packet.body.size() - 1U);
    switch (algorithm) {
        case 0:
            if (static_cast<std::uint64_t>(payload.size) > remaining_budget) {
                error = make_error(ErrorCode::CompressedDataLimitExceeded,
                                   packet.stream_offset,
                                   "uncompressed data exceeds configured limit");
                return false;
            }
            output.assign(payload.data, payload.data + payload.size);
            return true;
        case 1:
            return inflate_raw(payload, remaining_budget, output, error);
        case 2:
            return inflate_zlib(payload, remaining_budget, output, error);
        case 3:
            error = make_error(
                ErrorCode::UnsupportedCompressionAlgorithm,
                packet.stream_offset,
                "BZip2 is rejected because no bounded decoder is built in");
            return false;
        default:
            error = make_error(ErrorCode::UnsupportedCompressionAlgorithm,
                               packet.stream_offset,
                               "unknown compression algorithm");
            return false;
    }
}

void audit_packets(const std::vector<Packet>& packets, AuditContext& context,
                   std::uint32_t depth);

void inspect_compressed_packet(const Packet& packet, AuditContext& context,
                               std::uint32_t depth) {
    if (!context.options.inspect_compressed_packets) {
        return;
    }
    if (depth >= context.options.max_compression_depth) {
        add_finding(context, ErrorCode::CompressionRecursionLimit,
                    packet.stream_offset,
                    "nested compressed packet depth exceeds configured limit");
        return;
    }
    const std::uint64_t total_so_far =
        static_cast<std::uint64_t>(context.decompressed_total);
    if (total_so_far > context.options.max_decompressed_bytes) {
        add_finding(context, ErrorCode::CompressedDataLimitExceeded,
                    packet.stream_offset,
                    "decompressed data budget already exhausted");
        return;
    }
    const std::uint64_t remaining =
        context.options.max_decompressed_bytes - total_so_far;
    Bytes output;
    Error decompression_error;
    if (!decompress_packet(packet, remaining, output, decompression_error)) {
        add_finding(context, decompression_error.code,
                    packet.stream_offset, decompression_error.message);
        return;
    }
    context.decompressed_total += output.size();
    context.report.decrypted_or_parsed_compressed_bytes =
        context.decompressed_total;

    PacketLimits nested_limits;
    nested_limits.max_packet_body_size =
        std::min<std::uint64_t>(context.options.max_decompressed_bytes,
                                std::numeric_limits<std::uint32_t>::max());
    nested_limits.max_stream_body_size = nested_limits.max_packet_body_size;
    nested_limits.max_packets = 4096;
    nested_limits.max_partial_segments = 1024;
    PacketStreamResult nested =
        parse_packet_stream(ByteView(output.data(), output.size()),
                            nested_limits);
    if (!nested.ok()) {
        add_finding(context, nested.error.code, packet.stream_offset,
                    "compressed packet does not contain a valid packet stream: " +
                        nested.error.message);
        return;
    }
    audit_packets(nested.packets, context, depth + 1U);
}

void audit_packet(const Packet& packet, AuditContext& context,
                  std::uint32_t depth) {
    audit_weak_algorithms(packet, context);

    if (packet.tag == PacketTag::SymmetricallyEncryptedData ||
        packet.tag == PacketTag::SymmetricallyEncryptedIntegrityProtectedData ||
        packet.tag == PacketTag::AeadEncryptedData) {
        audit_encryption_packet(packet, context);
    }

    if (packet.tag == PacketTag::LiteralData) {
        ++context.literal_count;
        if (context.options.reject_multiple_literal_packets &&
            context.literal_count > 1U) {
            add_finding(context, ErrorCode::EFAIL_MULTIPLE_LITERAL_PACKETS,
                        packet.stream_offset,
                        "multiple independent Literal Data packets in one message");
        }
    }
    if (is_cleartext_content(packet.tag)) {
        mark_cleartext(context, packet.stream_offset);
    }

    if (packet.tag == PacketTag::CompressedData) {
        inspect_compressed_packet(packet, context, depth);
    }
}

void audit_packets(const std::vector<Packet>& packets, AuditContext& context,
                   std::uint32_t depth) {
    for (const Packet& packet : packets) {
        audit_packet(packet, context, depth);
    }
}

}  // namespace

bool AuditReport::contains(ErrorCode code) const noexcept {
    return std::any_of(findings.begin(), findings.end(),
                       [code](const AuditFinding& finding) {
                           return finding.code == code;
                       });
}

const AuditFinding* AuditReport::first(ErrorCode code) const noexcept {
    for (const AuditFinding& finding : findings) {
        if (code == ErrorCode::Ok || finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

AuditReport audit_message(const std::vector<Packet>& packets,
                          const AuditOptions& options) {
    AuditReport report;
    report.packet_count = packets.size();
    AuditContext context{options, report};

    for (std::size_t index = 0; index < packets.size(); ++index) {
        context.top_packet_index = index;
        audit_packet(packets[index], context, 0U);
    }

    if (context.has_encryption && context.has_cleartext &&
        options.reject_plaintext_encrypted_mix) {
        const std::size_t offset =
            std::min(context.encryption_offset, context.cleartext_offset);
        add_finding(report, ErrorCode::EFAIL_PLAINTEXT_ENCRYPTED_MIX, 0,
                    offset,
                    "plaintext and encrypted content are mixed in one message");
    }
    report.decrypted_or_parsed_compressed_bytes = context.decompressed_total;
    return report;
}

AuditReport audit_message(ByteView input, const PacketLimits& limits,
                          const AuditOptions& options) {
    PacketStreamResult stream = parse_packet_stream(input, limits);
    if (!stream.ok()) {
        AuditReport report;
        report.packet_count = stream.packets.size();
        add_finding(report, stream.error.code, stream.packets.size(),
                    stream.error.offset, stream.error.message);
        return report;
    }
    return audit_message(stream.packets, options);
}

}  // namespace pgp
