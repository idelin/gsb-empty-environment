#pragma once

#include "emv/certificates.hpp"
#include "emv/unpredictable_number.hpp"

#include <cstdint>

namespace emv {

enum class OdaMethod {
    Sda,
    Dda,
    Cda
};

struct Aip {
    bool sda = false;
    bool dda = false;
    bool cda = false;
    Bytes raw;
};

struct OdaPolicy {
    OdaMethod method = OdaMethod::Cda;
    bool terminal_supports_sda = true;
    bool terminal_supports_dda = true;
    bool terminal_supports_cda = true;
    bool require_aip_in_static_auth_tag_list = true;
    bool require_un_in_transaction_input = true;
};

struct OdaRequest {
    // Static and certificate TLVs from selected application records. Tags from
    // multiple READ RECORD responses may be concatenated in this buffer.
    Bytes static_tlvs;

    // Raw TLV response to GENERATE AC, including 9F4B when CDA/DDA is used.
    Bytes generate_ac_tlvs;

    // Static record bytes to authenticate, excluding values appended from
    // 9F4A. May be empty when 9F4A is the complete static source.
    Bytes record_static_data;

    Bytes pdol_data;
    Bytes cdol_data;
    Bytes cdol2_data;

    Bytes unpredictable_number;
    std::uint64_t now_ms = 0;
    EmvDate today;
};

struct OdaVerification {
    IssuerPublicKey issuer;
    IccPublicKey icc;
    Aip aip;
    Bytes cid;
    Bytes application_cryptogram;
    Bytes unpredictable_number;
    OdaMethod method = OdaMethod::Cda;
};

struct SdadResult {
    Bytes icc_dynamic_number;
    Bytes cid;
    Bytes application_cryptogram;
    Bytes transaction_data_hash_code;
};

Result<Aip> parse_aip(const Bytes& value);

Result<Bytes> build_cda_transaction_hash_input(
    const Bytes& pdol_data,
    const Bytes& cdol_data,
    const Bytes& cdol2_data,
    const Bytes& generate_ac_tlvs);

Result<SdadResult> verify_cda_sdad(
    const RsaPublicKey& icc_key,
    const Bytes& sdad,
    const Bytes& expected_cid,
    const Bytes& expected_application_cryptogram,
    const Bytes& terminal_un,
    const Bytes& transaction_hash_input,
    const RsaRecoverFunction& recover,
    const HashFunction& hash);

class OdaVerifier {
public:
    OdaVerifier(CaPublicKey ca, RsaRecoverFunction recover,
                HashFunction hash);

    Result<OdaVerification> verify(
        const OdaRequest& request,
        UnpredictableNumberStore& un_store,
        const OdaPolicy& policy = {}) const;

private:
    CaPublicKey ca_;
    RsaRecoverFunction recover_;
    HashFunction hash_;
};

}  // namespace emv
