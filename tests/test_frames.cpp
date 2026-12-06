#include "test_support.hpp"

#include "p25_security/frame.hpp"

namespace p25test {

using namespace p25sec;

void run_frame_tests() {
    const p25sec::NidMessage nid = p25sec::decode_nid_message(0x1232);
    P25_CHECK_EQ(nid.nac, 0x123);
    P25_CHECK_EQ(nid.duid, p25sec::kDuidLdu2);
    P25_CHECK_EQ(p25sec::encode_nid_message(0xABC, p25sec::kDuidHdu), 0xABC0);

    p25sec::CryptoDescriptor hdu{};
    hdu.nac = 0x123;
    hdu.algid = p25sec::kAlgidAes256;
    hdu.kid = 0x1234;
    hdu.mi = mi_hex("112233445566778899");

    const p25sec::Bytes packed_hdu = p25sec::encode_task_packed_sync(hdu);
    P25_CHECK_EQ(packed_hdu.size(), 14U);
    const p25sec::ParseResult parsed_hdu = p25sec::parse_hdu_sync(packed_hdu);
    P25_CHECK(parsed_hdu.valid);
    P25_CHECK_EQ(parsed_hdu.error, p25sec::Error::Ok);
    P25_CHECK_EQ(parsed_hdu.descriptor.nac, hdu.nac);
    P25_CHECK_EQ(parsed_hdu.descriptor.algid, hdu.algid);
    P25_CHECK_EQ(parsed_hdu.descriptor.kid, hdu.kid);
    P25_CHECK(parsed_hdu.descriptor.mi == hdu.mi);

    const p25sec::Bytes ess = p25sec::encode_ess_octets(hdu);
    P25_CHECK_EQ(ess.size(), 12U);
    P25_CHECK_BYTES(ess, "112233445566778899841234");
    const p25sec::ParseResult parsed_ldu2 = p25sec::parse_ldu2_es(ess, hdu.nac);
    P25_CHECK(parsed_ldu2.valid);
    P25_CHECK_EQ(parsed_ldu2.descriptor.nac, hdu.nac);
    P25_CHECK_EQ(parsed_ldu2.descriptor.algid, hdu.algid);
    P25_CHECK_EQ(parsed_ldu2.descriptor.kid, hdu.kid);
    P25_CHECK(parsed_ldu2.descriptor.mi == hdu.mi);

    const p25sec::ParseResult short_parse = p25sec::parse_hdu_sync(p25sec::Bytes(8, 0));
    P25_CHECK(!short_parse.valid);
    P25_CHECK_EQ(short_parse.error, p25sec::Error::BufferTooSmall);

    const p25sec::ParseResult bad_nac_ess = p25sec::parse_ldu2_es(ess, 0x1000);
    P25_CHECK(!bad_nac_ess.valid);
    P25_CHECK_EQ(bad_nac_ess.error, p25sec::Error::InvalidNac);

    p25sec::CryptoDescriptor clear = hdu;
    clear.algid = p25sec::kAlgidClear;
    clear.kid = 0;
    clear.mi = Mi{};
    P25_CHECK_EQ(p25sec::check_algorithm(p25sec::kAlgidClear,
                                         p25sec::AlgorithmPolicy::StrictAes256Only),
                 p25sec::Error::PlaintextDowngrade);
    P25_CHECK_EQ(p25sec::validate_descriptor(clear,
                                              p25sec::AlgorithmPolicy::StrictAes256Only),
                 p25sec::Error::PlaintextDowngrade);

    p25sec::CryptoDescriptor aes128 = hdu;
    aes128.algid = p25sec::kAlgidAes128;
    P25_CHECK_EQ(p25sec::validate_descriptor(aes128,
                                             p25sec::AlgorithmPolicy::StrictAes256Only),
                 p25sec::Error::UnsupportedAlgid);

    p25sec::CryptoDescriptor aes256FramingAlias = hdu;
    aes256FramingAlias.algid = p25sec::kAlgidAes256OfbFraming;
    P25_CHECK_EQ(p25sec::validate_descriptor(aes256FramingAlias,
                                             p25sec::AlgorithmPolicy::StrictAes256Only),
                 p25sec::Error::UnsupportedAlgid);

    p25sec::CryptoDescriptor zero_mi = hdu;
    zero_mi.mi = Mi{};
    P25_CHECK_EQ(p25sec::validate_descriptor(zero_mi,
                                              p25sec::AlgorithmPolicy::StrictAes256Only),
                 p25sec::Error::InvalidMi);

    P25_CHECK_EQ(p25sec::validate_descriptor(hdu,
                                              p25sec::AlgorithmPolicy::StrictAes256Only),
                 p25sec::Error::Ok);

    const p25sec::ParseResult clear_wire = p25sec::parse_hdu_sync(
        p25sec::encode_task_packed_sync(clear));
    P25_CHECK(clear_wire.valid);
    P25_CHECK_EQ(clear_wire.descriptor.algid, p25sec::kAlgidClear);
}

} // namespace p25test
