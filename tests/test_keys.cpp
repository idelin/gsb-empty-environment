#include "test_framework.hpp"

#include "seos/seos.hpp"

using namespace seos;

namespace {

Bytes h(const std::string& hex) { return hexDecode(hex); }

const Bytes kMaster = h("000102030405060708090a0b0c0d0e0f");
const Bytes kOidA = h("a000000116");
const Bytes kOidB = h("a000000117");
const Bytes kDiv = h("0102030405060708");

}  // namespace

SEOS_TEST(diversify_pinned_vectors_and_shapes) {
    const CardKeys keys = deriveCardKeys(kMaster, kOidA, kDiv);

    CHECK_EQ(keys.kEnc.size(), 16U);
    CHECK_EQ(keys.kMac.size(), 16U);
    CHECK(keys.kEnc != keys.kMac);

    // 固定输入下的回归锚点（构造方式见 include/seos/keys.hpp 域分离 KDF）。
    CHECK_EQ(hexEncode(keys.kEnc), "95f66148660a1f485d7f57fc3bd5f82c");
    CHECK_EQ(hexEncode(keys.kMac), "0f3c07cc4109291f8057fd46fee36343");

    // 派生必须确定性可复现（宿主与卡片分散计算得到同一对密钥）。
    const CardKeys again = deriveCardKeys(kMaster, kOidA, kDiv);
    CHECK(constantTimeEqual(again.kEnc, keys.kEnc));
    CHECK(constantTimeEqual(again.kMac, keys.kMac));
}

SEOS_TEST(diversify_binds_master_oid_and_diversifier) {
    const CardKeys baseline = deriveCardKeys(kMaster, kOidA, kDiv);

    // 分散因子变化 -> 卡片密钥变化。
    Bytes divChanged = kDiv;
    divChanged[7] ^= 0x01;
    const CardKeys diffDiv = deriveCardKeys(kMaster, kOidA, divChanged);
    CHECK(!constantTimeEqual(diffDiv.kEnc, baseline.kEnc));
    CHECK(!constantTimeEqual(diffDiv.kMac, baseline.kMac));

    // ADF OID 变化 -> 密钥变化，阻断跨 ADF OID 串用凭证密钥。
    const CardKeys diffOid = deriveCardKeys(kMaster, kOidB, kDiv);
    CHECK_EQ(hexEncode(diffOid.kEnc), "616e778ad3a5b0d0ba9814646f1fd866");
    CHECK_EQ(hexEncode(diffOid.kMac), "c676348688a5326d179966e3a798a8fc");
    CHECK(!constantTimeEqual(diffOid.kEnc, baseline.kEnc));
    CHECK(!constantTimeEqual(diffOid.kMac, baseline.kMac));

    // 主密钥变化 -> 密钥变化。
    Bytes masterChanged = kMaster;
    masterChanged[0] ^= 0x80;
    const CardKeys diffMaster = deriveCardKeys(masterChanged, kOidA, kDiv);
    CHECK(!constantTimeEqual(diffMaster.kEnc, baseline.kEnc));
    CHECK(!constantTimeEqual(diffMaster.kMac, baseline.kMac));
}

SEOS_TEST(diversify_validates_inputs) {
    CHECK_THROWS(deriveCardKeys(Bytes(15, 0x00), kOidA, kDiv));
    CHECK_THROWS(deriveCardKeys(Bytes(16, 0x00), kOidA, Bytes(7, 0x00)));
    CHECK_THROWS(deriveCardKeys(Bytes(16, 0x00), Bytes{}, kDiv));
    CHECK_THROWS(deriveCardKeys(Bytes(16, 0x00), Bytes(65, 0x00), kDiv));
}
