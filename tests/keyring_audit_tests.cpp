#include "keyring_audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using keyring_audit::AuditOptions;
using keyring_audit::AuditResult;
using keyring_audit::Credentials;
using keyring_audit::KeyObject;
using keyring_audit::KeyringRoot;
using keyring_audit::KeyType;
using keyring_audit::PermissionClass;
using keyring_audit::RootKind;
using keyring_audit::Snapshot;
using keyring_audit::ViolationCode;

using Bytes = std::vector<std::uint8_t>;

constexpr std::int64_t kAuditTime = 1767225600;  // 2026-01-01T00:00:00Z

int g_failures = 0;

void report_failure(const char* file, int line, const char* expression) {
    std::cerr << file << ':' << line << ": CHECK failed: " << expression << '\n';
    ++g_failures;
}

#define CHECK(...)                                                   \
    do {                                                             \
        if (!(__VA_ARGS__)) {                                        \
            report_failure(__FILE__, __LINE__, #__VA_ARGS__);        \
            return false;                                            \
        }                                                            \
    } while (false)

std::size_t count_code(const AuditResult& result, ViolationCode code) {
    return static_cast<std::size_t>(std::count_if(
        result.violations.begin(), result.violations.end(),
        [code](const keyring_audit::Violation& violation) {
            return violation.code == code;
        }));
}

AuditOptions audit_options() {
    AuditOptions options;
    options.audit_time = kAuditTime;
    return options;
}

std::uint32_t segment(std::uint32_t bits, PermissionClass permission_class) {
    std::uint32_t shift = 0;
    switch (permission_class) {
        case PermissionClass::Possessor:
            shift = 24;
            break;
        case PermissionClass::User:
            shift = 16;
            break;
        case PermissionClass::Group:
            shift = 8;
            break;
        case PermissionClass::Other:
            shift = 0;
            break;
    }
    return (bits & 0x3fU) << shift;
}

std::uint32_t keyring_perm() {
    return segment(keyring_audit::key_perm::kView |
                       keyring_audit::key_perm::kSearch |
                       keyring_audit::key_perm::kLink,
                   PermissionClass::Possessor) |
           segment(keyring_audit::key_perm::kView |
                       keyring_audit::key_perm::kSearch |
                       keyring_audit::key_perm::kLink,
                   PermissionClass::User);
}

std::uint32_t private_perm() {
    return segment(keyring_audit::key_perm::kView |
                       keyring_audit::key_perm::kRead |
                       keyring_audit::key_perm::kSearch,
                   PermissionClass::Possessor) |
           segment(keyring_audit::key_perm::kView |
                       keyring_audit::key_perm::kRead |
                       keyring_audit::key_perm::kWrite |
                       keyring_audit::key_perm::kSearch |
                       keyring_audit::key_perm::kLink |
                       keyring_audit::key_perm::kSetattr,
                   PermissionClass::User);
}

std::uint32_t logon_perm() {
    return segment(keyring_audit::key_perm::kView |
                       keyring_audit::key_perm::kWrite |
                       keyring_audit::key_perm::kSearch,
                   PermissionClass::Possessor) |
           segment(keyring_audit::key_perm::kView |
                       keyring_audit::key_perm::kWrite |
                       keyring_audit::key_perm::kSearch,
                   PermissionClass::User);
}

KeyObject make_key(std::int32_t serial, KeyType type, std::uint32_t user_ns,
                   std::uint32_t session, std::uint32_t perm) {
    KeyObject key;
    key.serial = serial;
    key.type = type;
    key.uid = 1000;
    key.gid = 100;
    key.perm = perm;
    key.user_ns_id = user_ns;
    key.session_id = session;
    if (type == KeyType::Logon || type == KeyType::Encrypted) {
        key.high_risk_temporary = true;
        key.expiry = kAuditTime + 3600;
    }
    return key;
}

KeyringRoot make_root(std::int32_t serial, RootKind kind, std::uint32_t user_ns,
                      std::uint32_t session) {
    KeyringRoot root;
    root.serial = serial;
    root.kind = kind;
    root.user_ns_id = user_ns;
    root.session_id = session;
    root.subject.uid = 1000;
    root.subject.gid = 100;
    root.subject.possessor_keyring_serials.push_back(serial);
    return root;
}

Bytes make_length(std::size_t length) {
    Bytes encoded;
    if (length < 128U) {
        encoded.push_back(static_cast<std::uint8_t>(length));
        return encoded;
    }
    std::array<std::uint8_t, sizeof(std::size_t)> octets{};
    std::size_t count = 0;
    std::size_t remaining = length;
    while (remaining != 0U) {
        octets[count] = static_cast<std::uint8_t>(remaining & 0xffU);
        ++count;
        remaining >>= 8U;
    }
    encoded.push_back(static_cast<std::uint8_t>(0x80U | count));
    while (count != 0U) {
        --count;
        encoded.push_back(octets[count]);
    }
    return encoded;
}

Bytes tlv(std::uint8_t tag, const Bytes& content) {
    Bytes encoded;
    encoded.push_back(tag);
    const Bytes length = make_length(content.size());
    encoded.insert(encoded.end(), length.begin(), length.end());
    encoded.insert(encoded.end(), content.begin(), content.end());
    return encoded;
}

Bytes sequence(const std::vector<Bytes>& values) {
    Bytes content;
    for (const Bytes& value : values) {
        content.insert(content.end(), value.begin(), value.end());
    }
    return tlv(0x30U, content);
}

Bytes set_of(const Bytes& value) {
    return tlv(0x31U, value);
}

Bytes ascii(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

Bytes utf8(const std::string& text) {
    return tlv(0x0cU, ascii(text));
}

Bytes integer_from_magnitude(Bytes magnitude) {
    while (magnitude.size() > 1U && magnitude.front() == 0U) {
        magnitude.erase(magnitude.begin());
    }
    if (!magnitude.empty() && (magnitude.front() & 0x80U) != 0U) {
        magnitude.insert(magnitude.begin(), 0U);
    }
    return tlv(0x02U, magnitude);
}

Bytes integer_small(std::uint64_t value) {
    Bytes magnitude;
    do {
        magnitude.push_back(static_cast<std::uint8_t>(value & 0xffU));
        value >>= 8U;
    } while (value != 0U);
    std::reverse(magnitude.begin(), magnitude.end());
    return integer_from_magnitude(magnitude);
}

Bytes boolean_value(bool value) {
    return tlv(0x01U, Bytes{static_cast<std::uint8_t>(value ? 0xffU : 0x00U)});
}

Bytes null_value() {
    return tlv(0x05U, {});
}

Bytes octet_string(const Bytes& value) {
    return tlv(0x04U, value);
}

Bytes bit_string(const Bytes& value, std::uint8_t unused_bits = 0U) {
    Bytes content;
    content.push_back(unused_bits);
    content.insert(content.end(), value.begin(), value.end());
    return tlv(0x03U, content);
}

Bytes object_identifier(const std::string& dotted) {
    std::vector<std::uint64_t> arcs;
    std::uint64_t value = 0;
    for (const char character : dotted) {
        if (character == '.') {
            arcs.push_back(value);
            value = 0;
        } else {
            value = value * 10U +
                    static_cast<std::uint64_t>(character - '0');
        }
    }
    arcs.push_back(value);

    const auto encode_arc = [](std::uint64_t arc) {
        Bytes encoded;
        encoded.push_back(static_cast<std::uint8_t>(arc & 0x7fU));
        arc >>= 7U;
        while (arc != 0U) {
            encoded.push_back(static_cast<std::uint8_t>(0x80U | (arc & 0x7fU)));
            arc >>= 7U;
        }
        std::reverse(encoded.begin(), encoded.end());
        return encoded;
    };

    Bytes content;
    const std::uint64_t first = arcs[0] * 40U + arcs[1];
    const Bytes first_encoded = encode_arc(first);
    content.insert(content.end(), first_encoded.begin(), first_encoded.end());
    for (std::size_t index = 2; index < arcs.size(); ++index) {
        const Bytes encoded = encode_arc(arcs[index]);
        content.insert(content.end(), encoded.begin(), encoded.end());
    }
    return tlv(0x06U, content);
}

Bytes algorithm_identifier(const std::string& oid) {
    return sequence({object_identifier(oid), null_value()});
}

Bytes ec_algorithm_identifier(const std::string& curve_oid) {
    return sequence({object_identifier("1.2.840.10045.2.1"),
                     object_identifier(curve_oid)});
}

Bytes common_name(const std::string& name) {
    return sequence(
        {set_of(sequence({object_identifier("2.5.4.3"), utf8(name)}))});
}

Bytes utc_time(const std::string& text) {
    return tlv(0x17U, ascii(text));
}

Bytes validity() {
    return sequence({utc_time("250101000000Z"), utc_time("350101000000Z")});
}

Bytes rsa_modulus(std::size_t bits) {
    const std::size_t bytes = bits / 8U;
    Bytes modulus(bytes, 0x5bU);
    modulus.front() = 0xc1U;
    for (std::size_t index = 1; index < modulus.size(); ++index) {
        modulus[index] = static_cast<std::uint8_t>((index * 37U + 11U) & 0xffU);
    }
    return modulus;
}

Bytes rsa_spki(std::size_t bits) {
    const Bytes public_key =
        sequence({integer_from_magnitude(rsa_modulus(bits)),
                  integer_small(65537U)});
    return sequence({algorithm_identifier("1.2.840.113549.1.1.1"),
                     bit_string(public_key)});
}

Bytes ec_spki(const std::string& curve_oid, std::size_t coordinate_size) {
    Bytes point(1U + 2U * coordinate_size, 0x31U);
    point.front() = 0x04U;
    return sequence(
        {ec_algorithm_identifier(curve_oid), bit_string(point)});
}

Bytes extension(const std::string& oid, bool critical, const Bytes& value) {
    std::vector<Bytes> fields{object_identifier(oid)};
    if (critical) {
        fields.push_back(boolean_value(true));
    }
    fields.push_back(octet_string(value));
    return sequence(fields);
}

Bytes basic_constraints(bool ca) {
    std::vector<Bytes> fields;
    if (ca) {
        fields.push_back(boolean_value(true));
    }
    return sequence(fields);
}

Bytes key_usage(bool key_cert_sign) {
    const std::uint8_t bits = key_cert_sign ? 0x04U : 0x00U;
    return bit_string(Bytes{bits}, key_cert_sign ? 2U : 0U);
}

Bytes extensions(bool ca, bool key_cert_sign) {
    return tlv(0xa3U,
               sequence({extension("2.5.29.19", true, basic_constraints(ca)),
                         extension("2.5.29.15", true,
                                   key_usage(key_cert_sign))}));
}

Bytes certificate_with_validity(const Bytes& spki, const std::string& signature_oid,
                                bool ca, bool key_cert_sign,
                                const Bytes& validity_value) {
    const std::string issuer = "Tenant Audit Root";
    const std::string subject = "Tenant Audit Root";
    const Bytes tbs = sequence(
        {tlv(0xa0U, integer_small(2U)), integer_small(42U),
         algorithm_identifier(signature_oid), common_name(issuer),
         validity_value, common_name(subject), spki,
         extensions(ca, key_cert_sign)});
    const Bytes signature(64U, 0x5aU);
    return sequence({tbs, algorithm_identifier(signature_oid),
                     bit_string(signature)});
}

Bytes certificate(const Bytes& spki, const std::string& signature_oid, bool ca,
                  bool key_cert_sign) {
    return certificate_with_validity(spki, signature_oid, ca, key_cert_sign,
                                     validity());
}

Bytes rsa_certificate(std::size_t bits, const std::string& signature_oid, bool ca,
                      bool key_cert_sign) {
    return certificate(rsa_spki(bits), signature_oid, ca, key_cert_sign);
}

Snapshot legal_snapshot() {
    Snapshot snapshot;

    KeyObject tenant_a_session =
        make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    tenant_a_session.links = {101, 200, 201, 202};
    KeyObject tenant_a_nested =
        make_key(101, KeyType::Keyring, 1, 1, keyring_perm());
    tenant_a_nested.links = {203};
    KeyObject tenant_a_process =
        make_key(102, KeyType::Keyring, 1, 1, keyring_perm());
    tenant_a_process.links = {100};
    KeyObject tenant_a_thread =
        make_key(103, KeyType::Keyring, 1, 1, keyring_perm());
    tenant_a_thread.links = {102};
    KeyObject tenant_a_user =
        make_key(104, KeyType::Keyring, 1, 1, keyring_perm());
    tenant_a_user.links = {100};
    KeyObject tenant_b_session =
        make_key(110, KeyType::Keyring, 2, 2, keyring_perm());
    tenant_b_session.links = {210};
    KeyObject tenant_a_private =
        make_key(200, KeyType::User, 1, 1, private_perm());
    KeyObject tenant_a_logon =
        make_key(201, KeyType::Logon, 1, 1, logon_perm());
    KeyObject tenant_a_encrypted =
        make_key(202, KeyType::Encrypted, 1, 1, private_perm());
    KeyObject tenant_a_nested_private =
        make_key(203, KeyType::User, 1, 1, private_perm());
    KeyObject tenant_b_private =
        make_key(210, KeyType::User, 2, 2, private_perm());

    KeyObject trust_root =
        make_key(300, KeyType::Keyring, 0, 0, keyring_perm());
    trust_root.name = ".builtin_trusted_keys";
    trust_root.links = {400};
    KeyObject ca_key = make_key(400, KeyType::Asymmetric, 0, 0, private_perm());
    ca_key.name = "tenant-ca";
    ca_key.payload = rsa_certificate(2048U, "1.2.840.113549.1.1.11", true, true);

    snapshot.keys = {tenant_a_session, tenant_a_nested, tenant_a_process,
                     tenant_a_thread,  tenant_a_user,   tenant_b_session,
                     tenant_a_private, tenant_a_logon,  tenant_a_encrypted,
                     tenant_a_nested_private, tenant_b_private, trust_root,
                     ca_key};
    snapshot.roots = {
        make_root(100, RootKind::Session, 1, 1),
        make_root(102, RootKind::Process, 1, 1),
        make_root(103, RootKind::Thread, 1, 1),
        make_root(104, RootKind::User, 1, 1),
        make_root(110, RootKind::Session, 2, 2),
        make_root(300, RootKind::BuiltinTrustedKeys, 0, 0),
    };
    return snapshot;
}

Snapshot certificate_snapshot(const Bytes& der, bool trusted) {
    Snapshot snapshot;
    KeyObject key = make_key(400, KeyType::Asymmetric, 0, 0, private_perm());
    key.payload = der;
    snapshot.keys.push_back(key);
    if (trusted) {
        KeyObject root =
            make_key(300, KeyType::Keyring, 0, 0, keyring_perm());
        root.links = {400};
        snapshot.keys.push_back(root);
        snapshot.roots.push_back(
            make_root(300, RootKind::BuiltinTrustedKeys, 0, 0));
    }
    return snapshot;
}

bool test_legal_multi_tenant_snapshot() {
    const Snapshot snapshot = legal_snapshot();
    const AuditResult result = keyring_audit::audit_snapshot(snapshot, audit_options());
    if (!result.ok()) {
        for (const keyring_audit::Violation& violation : result.violations) {
            std::cerr << "unexpected: " << keyring_audit::to_string(violation.code)
                      << " key=" << violation.key_serial
                      << " root=" << violation.root_serial << ": "
                      << violation.message << '\n';
        }
    }
    CHECK(result.ok());
    CHECK(result.audited_roots.size() == 6U);

    const KeyObject* private_key = nullptr;
    for (const KeyObject& key : snapshot.keys) {
        if (key.serial == 200) {
            private_key = &key;
        }
    }
    CHECK(private_key != nullptr);

    Credentials owner;
    owner.uid = 1000;
    owner.gid = 999;
    const std::uint32_t owner_bits =
        keyring_audit::effective_permissions(*private_key, owner, snapshot.keys);
    const std::uint32_t expected_owner_bits =
        keyring_audit::key_perm::kView |
        keyring_audit::key_perm::kRead |
        keyring_audit::key_perm::kWrite |
        keyring_audit::key_perm::kSearch |
        keyring_audit::key_perm::kLink |
        keyring_audit::key_perm::kSetattr;
    if (owner_bits != expected_owner_bits) {
        std::cerr << "owner permission mismatch: got 0x" << std::hex << owner_bits
                  << " expected 0x" << expected_owner_bits << std::dec
                  << ", key uid=" << private_key->uid
                  << " cred uid=" << owner.uid << '\n';
    }
    CHECK(owner_bits == expected_owner_bits);

    Credentials group_member;
    group_member.uid = 2000;
    group_member.gid = 3000;
    group_member.supplementary_gids = {100};
    // The fixture does not grant KEY_GRP, so only OTH is selected.
    CHECK(keyring_audit::effective_permissions(*private_key, group_member,
                                               snapshot.keys) == 0U);

    Credentials possessor;
    possessor.uid = 2000;
    possessor.gid = 2000;
    possessor.possessor_keyring_serials = {100};
    CHECK(keyring_audit::effective_permissions(*private_key, possessor,
                                               snapshot.keys) ==
          (keyring_audit::key_perm::kView |
           keyring_audit::key_perm::kRead |
           keyring_audit::key_perm::kSearch));
    return true;
}

bool test_group_permission_selection() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {200};
    KeyObject key = make_key(200, KeyType::User, 1, 1, 0);
    key.perm = segment(keyring_audit::key_perm::kView |
                           keyring_audit::key_perm::kRead,
                       PermissionClass::Group);
    snapshot.keys = {root, key};

    Credentials group_member;
    group_member.uid = 2000;
    group_member.gid = 100;
    CHECK(keyring_audit::effective_permissions(key, group_member, snapshot.keys) ==
          (keyring_audit::key_perm::kView |
           keyring_audit::key_perm::kRead));
    return true;
}

bool test_cross_namespace_and_session_leak() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {200, 201};
    KeyObject other_namespace = make_key(200, KeyType::User, 2, 1, private_perm());
    KeyObject other_session = make_key(201, KeyType::Encrypted, 1, 2, private_perm());
    snapshot.keys = {root, other_namespace, other_session};
    snapshot.roots = {make_root(100, RootKind::Process, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(!result.ok());
    CHECK(count_code(result, ViolationCode::CrossNamespaceKeyLeak) == 2U);
    return true;
}

bool test_keyring_cycle() {
    Snapshot snapshot;
    KeyObject first = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    first.links = {101};
    KeyObject second = make_key(101, KeyType::Keyring, 1, 1, keyring_perm());
    second.links = {102};
    KeyObject third = make_key(102, KeyType::Keyring, 1, 1, keyring_perm());
    third.links = {100};
    snapshot.keys = {first, second, third};
    snapshot.roots = {make_root(100, RootKind::Session, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::KeyringCycle));
    return true;
}

bool test_keyring_depth_seven() {
    Snapshot snapshot;
    for (std::int32_t offset = 0; offset < 7; ++offset) {
        KeyObject key = make_key(200 + offset, KeyType::Keyring, 1, 1,
                                 keyring_perm());
        if (offset < 6) {
            key.links = {201 + offset};
        }
        snapshot.keys.push_back(key);
    }
    snapshot.roots = {make_root(200, RootKind::Session, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(!result.ok());
    CHECK(result.has(ViolationCode::KeyringDepthExceeded));
    return true;
}

bool test_other_permission_bits() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {200, 201};
    KeyObject read_key = make_key(200, KeyType::User, 1, 1, private_perm());
    read_key.perm |= keyring_audit::key_perm::kOtherRead;
    KeyObject setattr_key = make_key(201, KeyType::User, 1, 1, private_perm());
    setattr_key.perm |= keyring_audit::key_perm::kOtherSetattr;
    snapshot.keys = {root, read_key, setattr_key};
    snapshot.roots = {make_root(100, RootKind::Session, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::OtherReadPermission));
    CHECK(result.has(ViolationCode::OtherSetattrPermission));
    return true;
}

bool test_sensitive_group_permissions() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {200, 201};
    KeyObject group_read = make_key(200, KeyType::User, 1, 1, private_perm());
    group_read.perm |= keyring_audit::key_perm::kGroupRead;
    KeyObject group_setattr =
        make_key(201, KeyType::Encrypted, 1, 1, private_perm());
    group_setattr.perm |= keyring_audit::key_perm::kGroupSetattr;
    snapshot.keys = {root, group_read, group_setattr};
    snapshot.roots = {make_root(100, RootKind::Session, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::SensitiveGroupRead));
    CHECK(result.has(ViolationCode::SensitiveGroupSetattr));
    return true;
}

bool test_topology_object_validation() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {999};
    KeyObject duplicate = make_key(100, KeyType::User, 1, 1, private_perm());
    KeyObject non_keyring = make_key(200, KeyType::User, 1, 1, private_perm());
    non_keyring.links = {201};
    KeyObject invalid_serial = make_key(0, KeyType::User, 1, 1, private_perm());
    snapshot.keys = {root, duplicate, non_keyring, invalid_serial};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::DuplicateKeySerial));
    CHECK(result.has(ViolationCode::InvalidKeySerial));
    CHECK(result.has(ViolationCode::LinksOnNonKeyring));
    CHECK(result.has(ViolationCode::MissingLinkTarget));
    return true;
}

bool test_reserved_permission_bits() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {200};
    KeyObject key = make_key(200, KeyType::User, 1, 1, private_perm());
    key.perm |= 0x40000000U;
    snapshot.keys = {root, key};
    snapshot.roots = {make_root(100, RootKind::Session, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::ReservedPermissionBits));
    return true;
}

bool test_logon_read_bit() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {200};
    KeyObject logon = make_key(200, KeyType::Logon, 1, 1, logon_perm());
    logon.perm |= keyring_audit::key_perm::kUserRead;
    snapshot.keys = {root, logon};
    snapshot.roots = {make_root(100, RootKind::Session, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::LogonReadPermission));
    return true;
}

bool test_rsa_1024_rejected() {
    const Snapshot snapshot = certificate_snapshot(
        rsa_certificate(1024U, "1.2.840.113549.1.1.11", true, true), true);
    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::RsaKeyTooSmall));
    return true;
}

bool test_sha1_signature_rejected() {
    const Snapshot snapshot = certificate_snapshot(
        rsa_certificate(2048U, "1.2.840.113549.1.1.5", true, true), true);
    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::WeakOrUnsupportedSignatureAlgorithm));
    return true;
}

bool test_non_ca_trust_anchor_rejected() {
    const Snapshot snapshot = certificate_snapshot(
        rsa_certificate(2048U, "1.2.840.113549.1.1.11", false, true), true);
    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::CertificateAuthorityRequired));
    CHECK(result.has(ViolationCode::KeyCertSignWithoutCa));
    return true;
}

bool test_valid_ec_p256_trust_anchor() {
    const Snapshot snapshot = certificate_snapshot(
        certificate(ec_spki("1.2.840.10045.3.1.7", 32U),
                    "1.2.840.10045.4.3.2", true, true),
        true);
    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    if (!result.ok()) {
        for (const keyring_audit::Violation& violation : result.violations) {
            std::cerr << "unexpected EC: "
                      << keyring_audit::to_string(violation.code) << ": "
                      << violation.message << '\n';
        }
    }
    CHECK(result.ok());
    return true;
}

bool test_strict_der_rejects_trailing_and_indefinite() {
    Bytes valid =
        rsa_certificate(2048U, "1.2.840.113549.1.1.11", true, true);
    Bytes trailing = valid;
    trailing.push_back(0x00U);
    CHECK(keyring_audit::audit_snapshot(
              certificate_snapshot(trailing, true), audit_options())
              .has(ViolationCode::InvalidCertificateDer));

    Bytes indefinite = valid;
    indefinite[1] = 0x80U;
    CHECK(keyring_audit::audit_snapshot(
              certificate_snapshot(indefinite, true), audit_options())
              .has(ViolationCode::InvalidCertificateDer));

    const Bytes non_minimal_length{0x30U, 0x81U, 0x05U, 0x01U,
                                   0x01U, 0x00U, 0x00U, 0x00U};
    CHECK(keyring_audit::audit_snapshot(
              certificate_snapshot(non_minimal_length, true), audit_options())
              .has(ViolationCode::InvalidCertificateDer));
    return true;
}

bool test_certificate_validity_window() {
    const Bytes expired_der = certificate_with_validity(
        rsa_spki(2048U), "1.2.840.113549.1.1.11", true, true,
        sequence({utc_time("200101000000Z"), utc_time("210101000000Z")}));
    const AuditResult expired = keyring_audit::audit_snapshot(
        certificate_snapshot(expired_der, true), audit_options());
    CHECK(expired.has(ViolationCode::CertificateExpired));

    const Bytes future_der = certificate_with_validity(
        rsa_spki(2048U), "1.2.840.113549.1.1.11", true, true,
        sequence({utc_time("300101000000Z"), utc_time("400101000000Z")}));
    const AuditResult future = keyring_audit::audit_snapshot(
        certificate_snapshot(future_der, true), audit_options());
    CHECK(future.has(ViolationCode::CertificateNotYetValid));

    const Bytes generalized_der = certificate_with_validity(
        rsa_spki(2048U), "1.2.840.113549.1.1.11", true, true,
        sequence({tlv(0x18U, ascii("20250101000000Z")),
                  tlv(0x18U, ascii("20350101000000Z"))}));
    CHECK(keyring_audit::audit_snapshot(
              certificate_snapshot(generalized_der, true), audit_options())
              .ok());
    return true;
}

bool test_valid_ec_p384_trust_anchor() {
    const Snapshot snapshot = certificate_snapshot(
        certificate(ec_spki("1.3.132.0.34", 48U),
                    "1.2.840.10045.4.3.3", true, true),
        true);
    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.ok());
    return true;
}

bool test_expired_high_risk_key_rejected() {
    Snapshot snapshot;
    KeyObject root = make_key(100, KeyType::Keyring, 1, 1, keyring_perm());
    root.links = {200, 201};
    KeyObject missing = make_key(200, KeyType::Encrypted, 1, 1, private_perm());
    missing.high_risk_temporary = true;
    missing.expiry.reset();
    KeyObject expired = make_key(201, KeyType::Logon, 1, 1, logon_perm());
    expired.high_risk_temporary = true;
    expired.expiry = kAuditTime - 1;
    snapshot.keys = {root, missing, expired};
    snapshot.roots = {make_root(100, RootKind::Session, 1, 1)};

    const AuditResult result =
        keyring_audit::audit_snapshot(snapshot, audit_options());
    CHECK(result.has(ViolationCode::MissingExpiry));
    CHECK(result.has(ViolationCode::ExpiredKey));
    return true;
}

struct TestCase {
    const char* name;
    bool (*function)();
};

}  // namespace

int main() {
    const std::vector<TestCase> tests{
        {"legal multi-tenant snapshot", test_legal_multi_tenant_snapshot},
        {"group permission selection", test_group_permission_selection},
        {"cross namespace and session leak", test_cross_namespace_and_session_leak},
        {"keyring cycle", test_keyring_cycle},
        {"keyring depth seven", test_keyring_depth_seven},
        {"KEY_OTH dangerous bits", test_other_permission_bits},
        {"sensitive KEY_GRP bits", test_sensitive_group_permissions},
        {"topology object validation", test_topology_object_validation},
        {"reserved permission bits", test_reserved_permission_bits},
        {"logon READ bit", test_logon_read_bit},
        {"RSA 1024 rejected", test_rsa_1024_rejected},
        {"SHA-1 rejected", test_sha1_signature_rejected},
        {"non-CA trust anchor rejected", test_non_ca_trust_anchor_rejected},
        {"valid EC P-256 trust anchor", test_valid_ec_p256_trust_anchor},
        {"strict DER rejection", test_strict_der_rejects_trailing_and_indefinite},
        {"certificate validity window", test_certificate_validity_window},
        {"valid EC P-384 trust anchor", test_valid_ec_p384_trust_anchor},
        {"expired high-risk key", test_expired_high_risk_key_rejected},
    };

    const int failures_before = g_failures;
    for (const TestCase& test : tests) {
        const int before = g_failures;
        const bool passed = test.function();
        if (!passed && g_failures == before) {
            std::cerr << "test returned false: " << test.name << '\n';
            ++g_failures;
        }
        if (g_failures == before) {
            std::cout << "[PASS] " << test.name << '\n';
        } else {
            std::cout << "[FAIL] " << test.name << '\n';
        }
    }

    if (g_failures != failures_before) {
        std::cerr << g_failures - failures_before << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "All keyring audit tests passed\n";
    return 0;
}
