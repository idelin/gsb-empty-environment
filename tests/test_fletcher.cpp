#include <cstdint>
#include <vector>

#include "test_framework.h"
#include "zfsv/fletcher.h"

using zfsv::Checksum;
using zfsv::fletcher4_be;
using zfsv::fletcher4_le;

TEST_CASE(fletcher4_zero_buffer_is_zero) {
    std::vector<uint8_t> buf(1024, 0);
    const Checksum sum = fletcher4_le(buf.data(), buf.size());
    CHECK_EQ_U64(sum.word[0], 0);
    CHECK_EQ_U64(sum.word[1], 0);
    CHECK_EQ_U64(sum.word[2], 0);
    CHECK_EQ_U64(sum.word[3], 0);
}

TEST_CASE(fletcher4_single_word_propagates) {
    // One 64-bit word: a = b = c = d = w.
    std::vector<uint8_t> buf(8, 0);
    zfsv::write_le64(buf.data(), 0x1122334455667788ULL);
    const Checksum sum = fletcher4_le(buf.data(), buf.size());
    CHECK_EQ_U64(sum.word[0], 0x1122334455667788ULL);
    CHECK_EQ_U64(sum.word[1], 0x1122334455667788ULL);
    CHECK_EQ_U64(sum.word[2], 0x1122334455667788ULL);
    CHECK_EQ_U64(sum.word[3], 0x1122334455667788ULL);
}

TEST_CASE(fletcher4_two_words_closed_form) {
    // w0, w1: a = w0+w1, b = 2w0+w1, c = 3w0+w1, d = 4w0+w1.
    const uint64_t w0 = 5;
    const uint64_t w1 = 7;
    std::vector<uint8_t> buf(16, 0);
    zfsv::write_le64(buf.data(), w0);
    zfsv::write_le64(buf.data() + 8, w1);
    const Checksum sum = fletcher4_le(buf.data(), buf.size());
    CHECK_EQ_U64(sum.word[0], w0 + w1);
    CHECK_EQ_U64(sum.word[1], 2 * w0 + w1);
    CHECK_EQ_U64(sum.word[2], 3 * w0 + w1);
    CHECK_EQ_U64(sum.word[3], 4 * w0 + w1);
}

TEST_CASE(fletcher4_wraps_mod_2_64) {
    std::vector<uint8_t> buf(16, 0);
    zfsv::write_le64(buf.data(), 0xFFFFFFFFFFFFFFFFULL);
    zfsv::write_le64(buf.data() + 8, 0xFFFFFFFFFFFFFFFFULL);
    const Checksum sum = fletcher4_le(buf.data(), buf.size());
    CHECK_EQ_U64(sum.word[0], 0xFFFFFFFFFFFFFFFEULL);
    CHECK_EQ_U64(sum.word[1], 0xFFFFFFFFFFFFFFFDULL);
    CHECK_EQ_U64(sum.word[2], 0xFFFFFFFFFFFFFFFCULL);
    CHECK_EQ_U64(sum.word[3], 0xFFFFFFFFFFFFFFFBULL);
}

TEST_CASE(fletcher4_endianness_differs) {
    std::vector<uint8_t> buf(8, 0);
    zfsv::write_le64(buf.data(), 0x0102030405060708ULL);
    const Checksum le = fletcher4_le(buf.data(), buf.size());
    const Checksum be = fletcher4_be(buf.data(), buf.size());
    CHECK(le != be);
    CHECK_EQ_U64(be.word[0], 0x0807060504030201ULL);
}

TEST_CASE(fletcher4_order_sensitive) {
    std::vector<uint8_t> a(16, 0);
    std::vector<uint8_t> b(16, 0);
    zfsv::write_le64(a.data(), 1);
    zfsv::write_le64(a.data() + 8, 2);
    zfsv::write_le64(b.data(), 2);
    zfsv::write_le64(b.data() + 8, 1);
    CHECK(fletcher4_le(a.data(), a.size()) != fletcher4_le(b.data(), b.size()));
}
