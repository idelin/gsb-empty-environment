#include "test_crypto.hpp"

#include "matter_case/case.hpp"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace matter_case;
using namespace matter_case::tlv;
using namespace matter_case::cert;
using namespace matter_case::case_proto;
using matter_case::test_support::MockCrypto;
using matter_case::test_support::Aes128Ccm;

int g_checks = 0;
int g_failures = 0;

void reportCheck(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expression);
    }
}

#define EXPECT_TRUE(condition) \
    reportCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define EXPECT_FALSE(condition) \
    reportCheck(!(condition), "!" #condition, __FILE__, __LINE__)
#define EXPECT_EQ(actual, expected) \
    reportCheck((actual) == (expected), #actual " == " #expected, __FILE__, __LINE__)
#define EXPECT_NE(actual, expected) \
    reportCheck((actual) != (expected), #actual " != " #expected, __FILE__, __LINE__)

#define EXPECT_OK(expression)                                                                  \
    do {                                                                                       \
        auto result_ = (expression);                                                           \
        reportCheck(result_.ok(), "OK(" #expression ")", __FILE__, __LINE__);                  \
        if (!result_.ok())                                                                     \
            std::printf("  error=%s message=%s\n",                                             \
                        errorCodeName(result_.error().code), result_.error().message.c_str()); \
    } while (0)

#define EXPECT_STATUS_OK(expression)                                                           \
    do {                                                                                       \
        Status status_ = (expression);                                                         \
        reportCheck(status_.ok, "STATUS_OK(" #expression ")", __FILE__, __LINE__);             \
        if (!status_.ok)                                                                       \
            std::printf("  error=%s message=%s\n",                                             \
                        errorCodeName(status_.error.code), status_.error.message.c_str());     \
    } while (0)

#define EXPECT_ERROR_CODE(expression, expected_code)                                           \
    do {                                                                                       \
        auto result_ = (expression);                                                           \
        reportCheck(!result_.ok(), "expected error " #expression, __FILE__, __LINE__);         \
        if (result_.ok()) {                                                                    \
            std::printf("  expected error %s but succeeded\n", #expected_code);                \
        } else {                                                                               \
            reportCheck(result_.error().code == (expected_code),                               \
                        "error code == " #expected_code, __FILE__, __LINE__);                  \
            if (result_.error().code != (expected_code))                                       \
                std::printf("  actual=%s message=%s\n",                                        \
                            errorCodeName(result_.error().code),                               \
                            result_.error().message.c_str());                                   \
        }                                                                                      \
    } while (0)

using TestFunction = std::function<void()>;
std::vector<std::pair<const char*, TestFunction>>& testRegistry() {
    static std::vector<std::pair<const char*, TestFunction>> registry;
    return registry;
}

#define TEST(name)                                                                              \
    static void name();                                                                        \
    static struct TestRegistrar_##name {                                                       \
        TestRegistrar_##name() { testRegistry().emplace_back(#name, name); }                    \
    } registrar_##name;                                                                        \
    static void name()

struct Tenant {
    uint64_t fabric_id = 1;
    uint64_t gateway_node = 0x1001;
    uint64_t controller_node = 0x2002;
    Bytes ipk;
    EcdhKeyPair root_key;
    EcdhKeyPair ica_key;
    EcdhKeyPair gateway_key;
    EcdhKeyPair controller_key;
    Bytes root_certificate;
    Bytes ica_certificate;
    Bytes gateway_certificate;
    Bytes controller_certificate;
};

Bytes fixedIpk(uint64_t fabric_id) {
    Bytes ipk(16);
    for (size_t i = 0; i < ipk.size(); ++i)
        ipk[i] = static_cast<uint8_t>(0xa0 + i + (fabric_id & 0xff));
    return ipk;
}

EcdhKeyPair mustGenerateKey(CryptoCallbacks& crypto) {
    Result<EcdhKeyPair> key = crypto.generate_p256_keypair();
    if (!key.ok()) {
        std::printf("key generation failed: %s\n", errorCodeName(key.error().code));
        std::abort();
    }
    return key.value();
}

Bytes mustBuildCertificate(CryptoCallbacks& crypto, CertificateFields fields,
                           const Bytes& signing_private_key) {
    Result<Bytes> certificate = buildSignedCertificate(fields, crypto, signing_private_key);
    if (!certificate.ok()) {
        std::printf("certificate build failed: %s %s\n",
                    errorCodeName(certificate.error().code),
                    certificate.error().message.c_str());
        std::abort();
    }
    return certificate.value();
}

CertificateFields caCertificateFields(uint64_t fabric_id, const Bytes& public_key, bool root) {
    CertificateFields fields;
    fields.fabric_id = fabric_id;
    fields.public_key = public_key;
    fields.is_ca = true;
    fields.path_len = root ? 1 : 0;
    fields.key_usage = kKeyUsageKeyCertSign | (root ? kKeyUsageCrlSign : 0);
    fields.not_before_matter_epoch = 0;
    fields.not_after_matter_epoch = 2000000000;
    return fields;
}

CertificateFields nocCertificateFields(uint64_t fabric_id, uint64_t node_id, uint32_t cat,
                                      const Bytes& public_key) {
    CertificateFields fields;
    fields.fabric_id = fabric_id;
    fields.node_id = node_id;
    fields.case_auth_tags = {cat};
    fields.public_key = public_key;
    fields.is_ca = false;
    fields.key_usage = kKeyUsageDigitalSignature;
    fields.not_before_matter_epoch = 0;
    fields.not_after_matter_epoch = 2000000000;
    return fields;
}

Tenant createTenant(CryptoCallbacks& crypto, uint64_t fabric_id = 0x1000,
                    uint64_t gateway_node = 0x1001, uint64_t controller_node = 0x2002,
                    uint32_t gateway_cat = 0x00010002, uint32_t controller_cat = 0x00010001) {
    Tenant tenant;
    tenant.fabric_id = fabric_id;
    tenant.gateway_node = gateway_node;
    tenant.controller_node = controller_node;
    tenant.ipk = fixedIpk(fabric_id);
    tenant.root_key = mustGenerateKey(crypto);
    tenant.ica_key = mustGenerateKey(crypto);
    tenant.gateway_key = mustGenerateKey(crypto);
    tenant.controller_key = mustGenerateKey(crypto);

    tenant.root_certificate = mustBuildCertificate(
        crypto, caCertificateFields(fabric_id, tenant.root_key.public_key, true),
        tenant.root_key.private_key);
    tenant.ica_certificate = mustBuildCertificate(
        crypto, caCertificateFields(fabric_id, tenant.ica_key.public_key, false),
        tenant.root_key.private_key);
    tenant.gateway_certificate = mustBuildCertificate(
        crypto, nocCertificateFields(fabric_id, gateway_node, gateway_cat,
                                     tenant.gateway_key.public_key),
        tenant.ica_key.private_key);
    tenant.controller_certificate = mustBuildCertificate(
        crypto, nocCertificateFields(fabric_id, controller_node, controller_cat,
                                     tenant.controller_key.public_key),
        tenant.ica_key.private_key);
    return tenant;
}

ValidationOptions testPolicy(uint32_t required_cat) {
    ValidationOptions options;
    options.now_matter_epoch = 1000000000u;
    options.required_case_cat = required_cat;
    return options;
}

LocalFabricIdentity gatewayIdentity(const Tenant& tenant, uint32_t required_cat = 0x00010001) {
    LocalFabricIdentity identity;
    identity.fabric_id = tenant.fabric_id;
    identity.node_id = tenant.gateway_node;
    identity.ipk = tenant.ipk;
    identity.root_public_key = tenant.root_key.public_key;
    identity.root_certificate = tenant.root_certificate;
    identity.noc_certificate = tenant.gateway_certificate;
    identity.icac_certificate = tenant.ica_certificate;
    identity.noc_private_key = tenant.gateway_key.private_key;
    identity.peer_validation = testPolicy(required_cat);
    return identity;
}

InitiatorConfig controllerConfig(const Tenant& tenant, uint32_t required_cat = 0x00010001) {
    InitiatorConfig config;
    config.local.fabric_id = tenant.fabric_id;
    config.local.node_id = tenant.controller_node;
    config.local.ipk = tenant.ipk;
    config.local.root_public_key = tenant.root_key.public_key;
    config.local.root_certificate = tenant.root_certificate;
    config.local.icac_certificate = tenant.ica_certificate;
    config.local.noc_certificate = tenant.controller_certificate;
    config.local.noc_private_key = tenant.controller_key.private_key;
    config.local.peer_validation = testPolicy(required_cat);
    config.responder_node_id = tenant.gateway_node;
    config.initiator_session_id = 0x1234;
    return config;
}

ResponderConfig responderConfig(const Tenant& tenant, uint32_t required_cat = 0x00010001) {
    ResponderConfig config;
    config.fabrics.push_back(gatewayIdentity(tenant, required_cat));
    return config;
}

struct FullHandshake {
    Bytes sigma1;
    Bytes sigma2;
    Bytes sigma3;
    InitiatorCompletion initiator;
    ResponderCompletion responder;
};

FullHandshake runFullHandshake(CryptoCallbacks& crypto, const Tenant& tenant,
                              uint32_t required_cat = 0x00010001) {
    CaseInitiator initiator(crypto, controllerConfig(tenant, required_cat));
    Result<Bytes> sigma1 = initiator.startSigma1();
    if (!sigma1.ok()) std::abort();

    CaseResponder responder(crypto, responderConfig(tenant, required_cat));
    Result<Bytes> sigma2 = responder.handleSigma1(sigma1.value());
    if (!sigma2.ok()) std::abort();

    Result<InitiatorCompletion> initiator_done = initiator.handleSigma2(sigma2.value());
    if (!initiator_done.ok()) std::abort();

    Result<ResponderCompletion> responder_done =
        responder.handleSigma3(initiator_done.value().sigma3);
    if (!responder_done.ok()) std::abort();

    FullHandshake result;
    result.sigma1 = std::move(sigma1.value());
    result.sigma2 = std::move(sigma2.value());
    result.sigma3 = std::move(initiator_done.value().sigma3);
    result.initiator = std::move(initiator_done.value());
    result.responder = std::move(responder_done.value());
    return result;
}

TEST(tlv_roundtrip_supported_tags_types_and_containers) {
    Writer writer;
    writer.startStructure();
    writer.writeUInt8(Tag::context(1), 1);
    writer.writeUInt16(Tag::context(2), 258);
    writer.writeUInt32(Tag::context(3), 0x12345678u);
    writer.writeUInt64(Tag::context(4), 0x123456789abcdef0ULL);
    writer.writeInt(Tag::context(5), -42);
    writer.writeBool(Tag::context(6), true);
    writer.writeNull(Tag::context(7));
    writer.writeBytes(Tag::context(8), bytesFromString("byte-string"));
    writer.writeString(Tag::context(9), "h\xC3\xA9llo-matter");

    writer.startStructure(Tag::context(10));
    writer.writeUInt(Tag::context(1), 7);
    writer.endContainer();

    writer.startArray(Tag::context(11));
    writer.writeUInt(Tag::anonymous(), 1);
    writer.writeBytes(Tag::anonymous(), bytesFromString("array-bytes"));
    writer.endContainer();

    writer.writeUInt(Tag::common(0x0102), 42);
    writer.endContainer();

    Bytes encoded = writer.take();
    Element root;
    EXPECT_STATUS_OK(decodeRoot(encoded, root));
    EXPECT_EQ(root.type, ElementType::Structure);
    EXPECT_EQ(root.children.size(), 12u);

    uint64_t value64 = 0;
    EXPECT_TRUE(root.getContextUInt(4, value64));
    EXPECT_EQ(value64, 0x123456789abcdef0ULL);

    int64_t signed_value = 0;
    EXPECT_TRUE(root.getContextInt(5, signed_value));
    EXPECT_EQ(signed_value, -42);

    bool boolean_value = false;
    EXPECT_TRUE(root.getContextBool(6, boolean_value));
    EXPECT_TRUE(boolean_value);

    Bytes byte_value;
    EXPECT_TRUE(root.getContextBytes(8, byte_value));
    EXPECT_EQ(stringFromBytes(byte_value), std::string("byte-string"));

    std::string text_value;
    EXPECT_TRUE(root.getContextString(9, text_value));
    EXPECT_EQ(text_value, std::string("h\xC3\xA9llo-matter"));

    const Element* nested = root.findContext(10);
    EXPECT_TRUE(nested != nullptr);
    EXPECT_EQ(nested->children.size(), 1u);
    uint64_t nested_value = 0;
    EXPECT_TRUE(nested->getContextUInt(1, nested_value));
    EXPECT_EQ(nested_value, 7u);

    const Element* array = root.findContext(11);
    EXPECT_TRUE(array != nullptr);
    EXPECT_EQ(array->type, ElementType::Array);
    EXPECT_EQ(array->children.size(), 2u);
    EXPECT_EQ(array->children[0].tag.kind, TagKind::Anonymous);
    EXPECT_EQ(array->children[1].type, ElementType::ByteString1Length);

    const Element* common = root.findCommon(0x0102);
    EXPECT_TRUE(common != nullptr);
    EXPECT_EQ(common->unsigned_value, 42u);
}

TEST(tlv_rejects_duplicate_context_tag) {
    Writer writer;
    writer.startStructure();
    writer.writeUInt8(Tag::context(7), 1);
    writer.writeUInt8(Tag::context(7), 2);
    writer.endContainer();

    Element root;
    Status status = decodeRoot(writer.take(), root);
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::TlvDuplicateContextTag);
}

TEST(tlv_rejects_unclosed_trailing_depth_and_bad_utf8) {
    Bytes unclosed = {0x15, 0x21, 0x01, 0x01};
    Element root;
    Status status = decodeRoot(unclosed, root);
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::TlvUnclosedContainer);

    Writer simple;
    simple.startStructure();
    simple.writeUInt8(Tag::context(1), 1);
    simple.endContainer();
    Bytes trailing = simple.take();
    trailing.push_back(0x00);
    status = decodeRoot(trailing, root);
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::TlvTrailingBytes);

    Writer deep;
    deep.startStructure();
    for (int i = 0; i < 20; ++i)
        deep.startStructure(Tag::context(static_cast<uint8_t>(i)));
    deep.writeUInt8(Tag::context(1), 1);
    for (int i = 0; i < 20; ++i) deep.endContainer();
    deep.endContainer();
    status = decodeRoot(deep.take(), root);
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::TlvDepthExceeded);

    Bytes invalid_utf8 = {0x2c, 0x01, 0x01, 0xff};
    status = decodeRoot(invalid_utf8, root);
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::TlvInvalidValue);

    Bytes unsupported_tag_control = {0x81, 0x00, 0x00, 0x01};
    status = decodeRoot(unsupported_tag_control, root);
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::TlvUnsupportedTagControl);
}

TEST(aes128_ccm_known_block_and_authenticated_roundtrip) {
    Bytes key = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    Bytes block_input = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                         0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    Bytes expected_block = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                            0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    EXPECT_EQ(Aes128Ccm::encryptBlockWithKey(key, block_input), expected_block);

    Bytes nonce = bytesFromString("NCASE_Sigma2N");  // 13 bytes, matching L=2.
    Bytes aad = bytesFromString("aad");
    Bytes plaintext = bytesFromString("case-protected-payload");
    Bytes sealed = Aes128Ccm::seal(key, nonce, aad, plaintext);
    EXPECT_EQ(sealed.size(), plaintext.size() + 16u);
    std::optional<Bytes> opened = Aes128Ccm::open(key, nonce, aad, sealed);
    EXPECT_TRUE(opened.has_value());
    if (opened.has_value()) EXPECT_EQ(*opened, plaintext);

    Bytes tampered = sealed;
    tampered[0] ^= 0x01;
    EXPECT_FALSE(Aes128Ccm::open(key, nonce, aad, tampered).has_value());
    std::optional<Bytes> wrong_aad =
        Aes128Ccm::open(key, nonce, bytesFromString("other-aad"), sealed);
    EXPECT_FALSE(wrong_aad.has_value());
}

TEST(certificate_chain_validates_fabric_node_and_cat) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant tenant = createTenant(callbacks);

    CertificateChain chain{tenant.root_certificate, tenant.ica_certificate,
                           tenant.gateway_certificate};
    CertificateInfo node;
    Status chain_status =
        verifyCertificateChain(chain, callbacks, testPolicy(0x00010001), &node);
    EXPECT_TRUE(chain_status.ok);
    if (!chain_status.ok) {
        std::printf("  error=%s message=%s\n", errorCodeName(chain_status.error.code),
                    chain_status.error.message.c_str());
        return;
    }
    EXPECT_EQ(node.fabric_id, tenant.fabric_id);
    EXPECT_EQ(node.node_id, tenant.gateway_node);
    EXPECT_EQ(node.case_auth_tags.size(), 1u);
    EXPECT_EQ(node.case_auth_tags.front(), 0x00010002u);
    EXPECT_TRUE(catSatisfiesMinimum(0x00010001, node.case_auth_tags));

    Result<CertificateInfo> root = parseCertificate(tenant.root_certificate);
    EXPECT_OK(root);
    if (!root.ok()) return;
    EXPECT_TRUE(root.value().is_ca);
    EXPECT_TRUE((root.value().key_usage & kKeyUsageKeyCertSign) != 0);
    EXPECT_TRUE((root.value().key_usage & kKeyUsageCrlSign) != 0);
}

TEST(certificate_chain_blocks_cross_fabric) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant tenant_a = createTenant(callbacks, 0x1111, 0x1101, 0x1102);
    Tenant tenant_b = createTenant(callbacks, 0x2222, 0x2201, 0x2202);

    CertificateChain cross_chain{tenant_a.root_certificate, tenant_b.ica_certificate,
                                tenant_b.gateway_certificate};
    Status status = verifyCertificateChain(cross_chain, callbacks, testPolicy(0));
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::FabricMismatch);
}

TEST(certificate_rejects_illegal_node_id) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant bad_node = createTenant(callbacks, 0x3333, 0, 0x3302);

    CertificateChain chain{bad_node.root_certificate, bad_node.ica_certificate,
                          bad_node.gateway_certificate};
    Status status = verifyCertificateChain(chain, callbacks, testPolicy(0));
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::NodeIdInvalid);

    EXPECT_TRUE(isValidOperationalNodeId(1));
    EXPECT_FALSE(isValidOperationalNodeId(0));
    EXPECT_FALSE(isValidOperationalNodeId(UINT64_MAX));
    EXPECT_FALSE(isValidOperationalNodeId(0xFFFFFFFFFFFFFFFEULL));
}

TEST(certificate_rejects_cat_downgrade) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant low_cat = createTenant(callbacks, 0x4444, 0x4401, 0x4402, 0x00000001,
                                  0x00010001);

    CertificateChain chain{low_cat.root_certificate, low_cat.ica_certificate,
                           low_cat.gateway_certificate};
    Status status = verifyCertificateChain(chain, callbacks, testPolicy(0x00010001));
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::CatInsufficient);
}

TEST(certificate_rejects_tampered_signature) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant tenant = createTenant(callbacks, 0x5555, 0x5501, 0x5502);

    Bytes tampered = tenant.gateway_certificate;
    tampered[tampered.size() - 2] ^= 0xff;
    CertificateChain chain{tenant.root_certificate, tenant.ica_certificate, tampered};
    Status status = verifyCertificateChain(chain, callbacks, testPolicy(0));
    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.error.code, ErrorCode::CertificateChain);
}

TEST(case_full_three_step_handshake_exports_matching_keys) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant tenant = createTenant(callbacks, 0x6666, 0x6601, 0x6602);

    FullHandshake handshake = runFullHandshake(callbacks, tenant);
    EXPECT_EQ(handshake.initiator.session_keys.initiator_to_responder,
              handshake.responder.session_keys.initiator_to_responder);
    EXPECT_EQ(handshake.initiator.session_keys.responder_to_initiator,
              handshake.responder.session_keys.responder_to_initiator);
    EXPECT_NE(handshake.initiator.session_keys.initiator_to_responder,
              handshake.initiator.session_keys.responder_to_initiator);

    Result<Sigma1Message> sigma1 = parseSigma1(handshake.sigma1);
    EXPECT_OK(sigma1);
    EXPECT_EQ(sigma1.value().initiator_random.size(), kCaseRandomLength);
    EXPECT_EQ(sigma1.value().initiator_ephemeral_public_key.size(),
              kP256UncompressedPublicKeyLength);
    EXPECT_EQ(sigma1.value().destination_id.size(), kDestinationIdLength);

    Result<Sigma2Message> sigma2 = parseSigma2(handshake.sigma2);
    EXPECT_OK(sigma2);
    EXPECT_EQ(sigma2.value().responder_random.size(), kCaseRandomLength);
    EXPECT_TRUE(sigma2.value().encrypted2.size() > kAesCcmTagLength);

    Result<Sigma3Message> sigma3 = parseSigma3(handshake.sigma3);
    EXPECT_OK(sigma3);
    EXPECT_TRUE(sigma3.value().encrypted3.size() > kAesCcmTagLength);

    EXPECT_EQ(handshake.initiator.responder_certificate.fabric_id, tenant.fabric_id);
    EXPECT_EQ(handshake.responder.initiator_certificate.node_id, tenant.controller_node);
}

TEST(case_destination_id_tamper_is_rejected) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant tenant = createTenant(callbacks, 0x7777, 0x7701, 0x7702);

    CaseInitiator initiator(callbacks, controllerConfig(tenant));
    Result<Bytes> sigma1 = initiator.startSigma1();
    EXPECT_OK(sigma1);

    Result<Sigma1Message> parsed = parseSigma1(sigma1.value());
    EXPECT_OK(parsed);
    parsed.value().destination_id[0] ^= 0x01;
    Bytes tampered_sigma1 = encodeSigma1(parsed.value());

    CaseResponder responder(callbacks, responderConfig(tenant));
    Result<Bytes> result = responder.handleSigma1(tampered_sigma1);
    EXPECT_ERROR_CODE(result, ErrorCode::CrossFabric);
}

TEST(case_cross_fabric_sigma1_is_blocked_and_router_selects_fabric) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant tenant_a = createTenant(callbacks, 0x8888, 0x8801, 0x8802);
    Tenant tenant_b = createTenant(callbacks, 0x9999, 0x9901, 0x9902);

    InitiatorConfig foreign_config = controllerConfig(tenant_b);
    foreign_config.responder_node_id = tenant_a.gateway_node;
    CaseInitiator foreign_initiator(callbacks, foreign_config);
    Result<Bytes> foreign_sigma1 = foreign_initiator.startSigma1();
    EXPECT_OK(foreign_sigma1);

    CaseResponder responder_a(callbacks, ResponderConfig{{gatewayIdentity(tenant_a)}});
    Result<Bytes> blocked = responder_a.handleSigma1(foreign_sigma1.value());
    EXPECT_ERROR_CODE(blocked, ErrorCode::CrossFabric);

    CaseInitiator initiator_a(callbacks, controllerConfig(tenant_a));
    Result<Bytes> sigma1_a = initiator_a.startSigma1();
    EXPECT_OK(sigma1_a);

    ResponderConfig router_config;
    router_config.fabrics.push_back(gatewayIdentity(tenant_a));
    router_config.fabrics.push_back(gatewayIdentity(tenant_b));
    CaseResponder router(callbacks, router_config);
    Result<Bytes> sigma2_a = router.handleSigma1(sigma1_a.value());
    EXPECT_OK(sigma2_a);
    Result<Sigma2Message> parsed_sigma2 = parseSigma2(sigma2_a.value());
    EXPECT_OK(parsed_sigma2);
}

TEST(case_cat_downgrade_in_sigma2_is_rejected) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant low_cat = createTenant(callbacks, 0xaaaa, 0xaa01, 0xaa02, 0x00000001,
                                  0x00010001);

    CaseInitiator initiator(callbacks, controllerConfig(low_cat, 0x00010001));
    Result<Bytes> sigma1 = initiator.startSigma1();
    EXPECT_OK(sigma1);

    CaseResponder responder(callbacks, responderConfig(low_cat, 0x00010001));
    Result<Bytes> sigma2 = responder.handleSigma1(sigma1.value());
    EXPECT_OK(sigma2);

    Result<InitiatorCompletion> completion = initiator.handleSigma2(sigma2.value());
    EXPECT_ERROR_CODE(completion, ErrorCode::CatInsufficient);
}

TEST(case_tampered_sigma2_ciphertext_fails_authentication) {
    MockCrypto crypto;
    CryptoCallbacks callbacks = crypto.callbacks();
    Tenant tenant = createTenant(callbacks, 0xbbbb, 0xbb01, 0xbb02);

    CaseInitiator initiator(callbacks, controllerConfig(tenant));
    Result<Bytes> sigma1 = initiator.startSigma1();
    EXPECT_OK(sigma1);

    CaseResponder responder(callbacks, responderConfig(tenant));
    Result<Bytes> sigma2 = responder.handleSigma1(sigma1.value());
    EXPECT_OK(sigma2);

    Result<Sigma2Message> parsed = parseSigma2(sigma2.value());
    EXPECT_OK(parsed);
    parsed.value().encrypted2[0] ^= 0x01;
    Bytes tampered_sigma2 = encodeSigma2(parsed.value());

    Result<InitiatorCompletion> completion = initiator.handleSigma2(tampered_sigma2);
    EXPECT_ERROR_CODE(completion, ErrorCode::AeadFailed);
}

TEST(case_missing_crypto_callbacks_are_rejected) {
    CryptoCallbacks empty;
    Tenant tenant;
    InitiatorConfig config = controllerConfig(tenant);
    CaseInitiator initiator(empty, config);
    Result<Bytes> result = initiator.startSigma1();
    EXPECT_ERROR_CODE(result, ErrorCode::CryptoCallbackMissing);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    for (const auto& [name, function] : testRegistry()) {
        std::printf("[ RUN  ] %s\n", name);
        function();
        std::fflush(stdout);
        std::printf("[ DONE ] %s\n", name);
    }
    std::printf("\n%d assertions, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
