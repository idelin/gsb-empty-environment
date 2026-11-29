// Test cases consumed by test_pcapng_audit.cpp. Kept as an include so the
// harness and builder stay in one translation unit (zero extra targets).

TEST_CASE(sha256_matches_nist_vectors) {
    const struct {
        const char* input;
        const char* hex;
    } vectors[] = {
        {"",
         "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc",
         "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    };

    for (const auto& vector : vectors) {
        const auto* input =
            reinterpret_cast<const uint8_t*>(vector.input);
        uint8_t digest[32];
        pcapng_audit::Sha256::hash(input, std::strlen(vector.input),
                                   digest);
        static const char hex_digits[] = "0123456789abcdef";
        for (size_t i = 0; i < 32; ++i) {
            CHECK(hex_digits[digest[i] >> 4] == vector.hex[i * 2]);
            CHECK(hex_digits[digest[i] & 0x0Fu] ==
                  vector.hex[i * 2 + 1]);
        }
    }
}

TEST_CASE(sha256_handles_messages_spanning_padding_blocks) {
    // 60 'a' bytes force the two-block padding path (tail longer than 55),
    // plus a 1,000-byte stream exercising many full blocks in update().
    std::vector<uint8_t> sixty(60u, 'a');
    uint8_t digest[32];
    pcapng_audit::Sha256::hash(sixty.data(), sixty.size(), digest);
    static const char expected_sixty[] =
        "11ee391211c6256460b6ed375957fadd8061cafbb31daf967db875aebd5aaad4";
    static const char hex_digits[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        CHECK(hex_digits[digest[i] >> 4] == expected_sixty[i * 2]);
        CHECK(hex_digits[digest[i] & 0x0Fu] ==
              expected_sixty[i * 2 + 1]);
    }

    std::vector<uint8_t> big(1000u, 0x5Au);
    pcapng_audit::Sha256::hash(big.data(), big.size(), digest);

    // Streaming through split update() calls must match the one-shot hash.
    pcapng_audit::Sha256 split;
    split.update(big.data(), 333u);
    split.update(big.data() + 333u, 667u);
    uint8_t split_digest[32];
    split.finish(split_digest);
    CHECK(std::memcmp(digest, split_digest, 32) == 0);

    // The 60-byte hash must also match the split-update construction.
    pcapng_audit::Sha256 split_sixty;
    split_sixty.update(sixty.data(), 56u);
    split_sixty.update(sixty.data() + 56u, 4u);
    uint8_t split_sixty_digest[32];
    split_sixty.finish(split_sixty_digest);
    uint8_t sixty_again[32];
    pcapng_audit::Sha256::hash(sixty.data(), sixty.size(), sixty_again);
    CHECK(std::memcmp(sixty_again, split_sixty_digest, 32) == 0);
}

TEST_CASE(valid_multi_section_little_and_big_endian) {
    // First section: little-endian, unspecified section length, IDB + EPB
    // protected by a SHA-256 epb_hash.
    Builder le;
    le.shb(0xFFFFFFFFFFFFFFFFull);
    le.idb(0u, {6u});  // SnapLen 0 (no limit), if_tsresol = 6
    le.epb(0u, packet_a(), 64u, true);
    le.isb(0u);

    // Second section: big-endian with an exact Section Length. Its body
    // (all non-SHB blocks) is measured separately.
    Builder be_body(true);
    be_body.idb(128u);
    be_body.epb(0u, packet_b(), static_cast<uint32_t>(packet_b().size()), true);
    be_body.nrb();

    Builder be(true);
    be.shb(be_body.size());
    be.bytes(be_body.data());

    std::vector<uint8_t> stream = le.data();
    stream.insert(stream.end(), be.data().begin(), be.data().end());

    const AuditReport report = run(stream);
    CHECK(report.ok);
    CHECK(report.error == AuditError::None);
    CHECK(report.counters.sections == 2u);
    CHECK(report.counters.interfaces == 2u);
    CHECK(report.counters.shb_blocks == 2u);
    CHECK(report.counters.idb_blocks == 2u);
    CHECK(report.counters.epb_blocks == 2u);
    CHECK(report.counters.isb_blocks == 1u);
    CHECK(report.counters.nrb_blocks == 1u);
    CHECK(report.counters.epb_hash_verified == 2u);
}

TEST_CASE(empty_input_is_rejected) {
    const AuditReport report = run({});
    CHECK(!report.ok);
    CHECK(report.error == AuditError::EmptyInput);
}

TEST_CASE(first_block_not_shb_is_rejected) {
    Builder builder;
    builder.idb(64u);
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::FirstBlockNotShb);
}

TEST_CASE(bad_byte_order_magic_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.mutable_data()[8] = 0x00u;
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::BadByteOrderMagic);
}

TEST_CASE(unsupported_version_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.mutable_data()[12] = 0x02u;  // Major version 2
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::UnsupportedVersion);
}

TEST_CASE(leading_and_trailing_block_length_mismatch) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(64u);
    // Corrupt the trailing Block Total Length (last four bytes of SHB).
    const size_t shb_start = builder.block_offset(0);
    const size_t shb_size = 32u;
    builder.mutable_data()[shb_start + shb_size - 1] ^= 0x01u;
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::BlockLengthMismatch);
}

TEST_CASE(block_smaller_than_twelve_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.mutable_data()[4] = 0x08u;  // Block Total Length = 8
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::BlockTooSmall);
}

TEST_CASE(unaligned_block_length_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.mutable_data()[4] = 0x1Du;  // 29, not 32-bit aligned
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::BlockNotAligned);
}

TEST_CASE(block_extending_past_stream_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    std::vector<uint8_t> truncated(builder.data().begin(),
                                   builder.data().end() - 4);
    const AuditReport report = run(truncated);
    CHECK(!report.ok);
    CHECK(report.error == AuditError::BlockOutOfBounds);
}

TEST_CASE(declared_section_length_mismatch) {
    Builder body;
    body.idb(64u);
    body.epb(0u, packet_a(), 64u);

    Builder builder;
    builder.shb(body.size());
    builder.bytes(body.data());

    // Tamper with the declared Section Length (offset 16 inside SHB).
    builder.mutable_data()[16] ^= 0xFFu;
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::SectionLengthMismatch);
}

TEST_CASE(exact_section_length_is_accepted) {
    Builder body;
    body.idb(64u);
    body.epb(0u, packet_a(), static_cast<uint32_t>(packet_a().size()));

    Builder builder;
    builder.shb(body.size());
    builder.bytes(body.data());

    const AuditReport report = run(builder.data());
    CHECK(report.ok);
    CHECK(report.counters.sections == 1u);
}

TEST_CASE(non_zero_option_padding_is_rejected) {
    // Build an SHB whose option area holds a 1-byte comment followed by
    // three alignment padding bytes, then poison the last padding byte.
    Builder builder(false);
    // SHB fixed fields.
    builder.u32(0x1A2B3C4Du);
    builder.u16(1u);
    builder.u16(0u);
    builder.u64(0xFFFFFFFFFFFFFFFFull);
    // Comment option with one value byte + 3 zero padding bytes.
    builder.u16(1u);
    builder.u16(1u);
    builder.u8('x');
    builder.u8(0u);
    builder.u8(0u);
    builder.u8(0xABu);  // poisoned padding
    builder.end_of_options();
    const size_t shb_body_start = 0u;
    (void)shb_body_start;

    // Re-frame manually as a proper SHB block.
    std::vector<uint8_t> inner = builder.data();
    std::vector<uint8_t> stream;
    auto append_le32 = [&stream](uint32_t value) {
        stream.push_back(static_cast<uint8_t>(value));
        stream.push_back(static_cast<uint8_t>(value >> 8));
        stream.push_back(static_cast<uint8_t>(value >> 16));
        stream.push_back(static_cast<uint8_t>(value >> 24));
    };
    const uint32_t total = static_cast<uint32_t>(8u + inner.size() + 4u);
    append_le32(pcapng_audit::kBlockTypeShb);
    append_le32(total);
    stream.insert(stream.end(), inner.begin(), inner.end());
    append_le32(total);

    const AuditReport report = run(stream);
    CHECK(!report.ok);
    CHECK(report.error == AuditError::OptionPaddingNonZero);
}

TEST_CASE(bytes_hidden_after_endofopt_are_rejected) {
    // SHB: fixed fields + opt_endofopt, then four smuggled bytes, all
    // correctly accounted in the block length so only the option audit
    // can catch the hidden tail.
    std::vector<uint8_t> stream;
    auto append_le32 = [&stream](uint32_t value) {
        stream.push_back(static_cast<uint8_t>(value));
        stream.push_back(static_cast<uint8_t>(value >> 8));
        stream.push_back(static_cast<uint8_t>(value >> 16));
        stream.push_back(static_cast<uint8_t>(value >> 24));
    };
    std::vector<uint8_t> body;
    auto body_le32 = [&body](uint32_t value) {
        body.push_back(static_cast<uint8_t>(value));
        body.push_back(static_cast<uint8_t>(value >> 8));
        body.push_back(static_cast<uint8_t>(value >> 16));
        body.push_back(static_cast<uint8_t>(value >> 24));
    };
    auto body_le16 = [&body](uint16_t value) {
        body.push_back(static_cast<uint8_t>(value));
        body.push_back(static_cast<uint8_t>(value >> 8));
    };
    body_le32(0x1A2B3C4Du);
    body_le16(1u);
    body_le16(0u);
    for (int i = 0; i < 8; ++i) {
        body.push_back(static_cast<uint8_t>(
            0xFFFFFFFFFFFFFFFFull >> (i * 8)));
    }
    body_le16(0u);
    body_le16(0u);  // opt_endofopt
    const std::vector<uint8_t> hidden = {0x01u, 0x02u, 0x03u, 0x04u};
    body.insert(body.end(), hidden.begin(), hidden.end());

    const uint32_t total = static_cast<uint32_t>(8u + body.size() + 4u);
    append_le32(pcapng_audit::kBlockTypeShb);
    append_le32(total);
    stream.insert(stream.end(), body.begin(), body.end());
    append_le32(total);

    const AuditReport report = run(stream);
    CHECK(!report.ok);
    CHECK(report.error == AuditError::TrailingBytesAfterEndOfOpt);
}

TEST_CASE(endofopt_with_non_zero_length_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    // opt_endofopt lives at SHB offset 24; give its length a non-zero value.
    builder.mutable_data()[26] = 0x02u;
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::EndOfOptWithNonZeroLength);
}

TEST_CASE(duplicate_single_value_option_is_rejected) {
    // Hand-build an IDB carrying two if_tsresol (code 9) single-valued
    // options, with correct framing so only the duplicate rule can fail.
    std::vector<uint8_t> stream;
    auto le16 = [&stream](uint16_t value) {
        stream.push_back(static_cast<uint8_t>(value));
        stream.push_back(static_cast<uint8_t>(value >> 8));
    };
    auto le32 = [&stream](uint32_t value) {
        stream.push_back(static_cast<uint8_t>(value));
        stream.push_back(static_cast<uint8_t>(value >> 8));
        stream.push_back(static_cast<uint8_t>(value >> 16));
        stream.push_back(static_cast<uint8_t>(value >> 24));
    };
    auto le64 = [&stream](uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            stream.push_back(static_cast<uint8_t>(value >> (i * 8)));
        }
    };

    // SHB (32 bytes).
    le32(pcapng_audit::kBlockTypeShb);
    le32(32u);
    le32(0x1A2B3C4Du);
    le16(1u);
    le16(0u);
    le64(0xFFFFFFFFFFFFFFFFull);
    le16(0u);
    le16(0u);
    le32(32u);

    // IDB: header(8) + fixed(8) + two tsresol options (8 each) +
    // endofopt(4) + trailer(4) = 40 bytes.
    std::vector<uint8_t> body;
    auto body16 = [&body](uint16_t value) {
        body.push_back(static_cast<uint8_t>(value));
        body.push_back(static_cast<uint8_t>(value >> 8));
    };
    auto body32 = [&body](uint32_t value) {
        body.push_back(static_cast<uint8_t>(value));
        body.push_back(static_cast<uint8_t>(value >> 8));
        body.push_back(static_cast<uint8_t>(value >> 16));
        body.push_back(static_cast<uint8_t>(value >> 24));
    };
    body16(1u);   // link type
    body16(0u);   // reserved
    body32(64u);  // snap length
    for (int n = 0; n < 2; ++n) {
        body16(9u);  // if_tsresol
        body16(1u);  // length 1
        body.push_back(6u);
        body.push_back(0u);
        body.push_back(0u);
        body.push_back(0u);
    }
    body16(0u);
    body16(0u);

    const uint32_t idb_total =
        static_cast<uint32_t>(8u + body.size() + 4u);
    le32(pcapng_audit::kBlockTypeIdb);
    le32(idb_total);
    stream.insert(stream.end(), body.begin(), body.end());
    le32(idb_total);

    const AuditReport report = run(stream);
    CHECK(!report.ok);
    CHECK(report.error == AuditError::DuplicateSingleValueOption);
}

TEST_CASE(out_of_range_interface_id_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(64u);
    builder.epb(7u, packet_a(), 64u);  // only interface 0 exists
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::BadInterfaceId);
}

TEST_CASE(captured_len_exceeding_snaplen_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(4u);  // SnapLen 4, packet carries 7 bytes
    builder.epb(0u, packet_a(), static_cast<uint32_t>(packet_a().size()));
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::CapturedExceedsSnapLen);
}

TEST_CASE(captured_len_exceeding_original_len_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(0u);
    builder.epb(0u, packet_a(), 2u);  // original < captured
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::CapturedExceedsOriginal);
}

TEST_CASE(non_zero_packet_padding_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(0u);
    builder.epb(0u, packet_a(), static_cast<uint32_t>(packet_a().size()));
    // 7-byte packet => one padding byte right after the captured bytes.
    const size_t shb_size = 32u;
    const size_t idb_size = 24u;
    const size_t padding_offset = shb_size + idb_size + 20u + 7u;
    builder.mutable_data()[padding_offset] = 0x55u;
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::PacketPaddingNonZero);
}

TEST_CASE(tampered_packet_fails_epb_hash_verification) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(0u);
    builder.epb(0u, packet_a(), static_cast<uint32_t>(packet_a().size()), true);

    // Flip one payload byte; the recorded SHA-256 digest stays unchanged.
    const size_t shb_size = 32u;
    const size_t idb_size = 24u;
    const size_t packet_offset = shb_size + idb_size + 20u;
    builder.mutable_data()[packet_offset] ^= 0x01u;

    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::EpbHashMismatch);
}

TEST_CASE(epb_hash_with_wrong_length_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(0u);
    // SHA-256 algorithm byte (0x04) but an option shorter than 33 bytes.
    std::vector<uint8_t> bogus_hash = {0x04u, 0x00u, 0x00u};
    builder.epb(0u, packet_a(), static_cast<uint32_t>(packet_a().size()), false, &bogus_hash);

    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::EpbHashBadLength);
}

TEST_CASE(big_endian_section_is_audited_correctly) {
    Builder body(true);
    body.idb(0u);
    body.epb(0u, packet_b(), static_cast<uint32_t>(packet_b().size()), true);

    Builder builder(true);
    builder.shb(body.size());
    builder.bytes(body.data());

    const AuditReport report = run(builder.data());
    CHECK(report.ok);
    CHECK(report.counters.epb_hash_verified == 1u);
}

TEST_CASE(idb_reserved_non_zero_is_rejected) {
    Builder builder;
    builder.shb(0xFFFFFFFFFFFFFFFFull);
    builder.idb(64u);
    // IDB starts after the 32-byte SHB; Reserved sits at block offset 10.
    builder.mutable_data()[32u + 10u] = 0x01u;
    const AuditReport report = run(builder.data());
    CHECK(!report.ok);
    CHECK(report.error == AuditError::IdbReservedNonZero);
}
