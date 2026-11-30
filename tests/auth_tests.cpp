#include "uefi/auth.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace uefi::auth;

int g_failures = 0;

void check(bool condition, const char* expression, const char* test_name, int line) {
    if (!condition) {
        std::cerr << test_name << ':' << line << ": check failed: " << expression << '\n';
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __func__, __LINE__)

Bytes copy_bytes(ByteView view) {
    if (view.empty()) {
        return Bytes{};
    }
    return Bytes(view.bytes, view.bytes + view.size);
}

ByteView view_of(const Bytes& value) {
    return ByteView(value);
}

EfiTime make_time(std::uint16_t year,
                  std::uint8_t month,
                  std::uint8_t day,
                  std::uint8_t hour = 0U,
                  std::uint8_t minute = 0U,
                  std::uint8_t second = 0U) {
    EfiTime time;
    time.year = year;
    time.month = month;
    time.day = day;
    time.hour = hour;
    time.minute = minute;
    time.second = second;
    return time;
}

Bytes make_time_bytes(const EfiTime& time) {
    auto serialized = serialize_efi_time(time);
    CHECK(serialized.ok());
    if (!serialized.ok()) {
        return Bytes(16U, 0U);
    }
    return Bytes(serialized.value.begin(), serialized.value.end());
}

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes output;
    for (const Bytes& part : parts) {
        output.insert(output.end(), part.begin(), part.end());
    }
    return output;
}

Bytes concat(const std::vector<Bytes>& parts) {
    Bytes output;
    for (const Bytes& part : parts) {
        output.insert(output.end(), part.begin(), part.end());
    }
    return output;
}

Bytes der_length(std::size_t length) {
    if (length < 128U) {
        return Bytes{static_cast<std::uint8_t>(length)};
    }
    std::array<std::uint8_t, sizeof(std::size_t)> encoded{};
    std::size_t count = 0;
    std::size_t remaining = length;
    while (remaining != 0U) {
        encoded[encoded.size() - 1U - count] = static_cast<std::uint8_t>(remaining & 0xffU);
        remaining >>= 8U;
        ++count;
    }
    Bytes output;
    output.push_back(static_cast<std::uint8_t>(0x80U | static_cast<std::uint8_t>(count)));
    output.insert(output.end(), encoded.begin() + static_cast<std::ptrdiff_t>(encoded.size() - count),
                  encoded.end());
    return output;
}

Bytes der(std::uint8_t tag, const Bytes& content) {
    Bytes output;
    output.push_back(tag);
    const Bytes length = der_length(content.size());
    output.insert(output.end(), length.begin(), length.end());
    output.insert(output.end(), content.begin(), content.end());
    return output;
}

Bytes der_sequence(std::initializer_list<Bytes> elements) {
    return der(0x30U, concat(elements));
}

Bytes der_sequence(const std::vector<Bytes>& elements) {
    return der(0x30U, concat(elements));
}

Bytes der_set(std::initializer_list<Bytes> elements) {
    std::vector<Bytes> sorted(elements.begin(), elements.end());
    std::sort(sorted.begin(), sorted.end());
    return der(0x31U, concat(sorted));
}

Bytes der_oid(const Bytes& content) {
    return der(0x06U, content);
}

Bytes der_integer_one() {
    return der(0x02U, Bytes{0x01U});
}

Bytes der_octet_string(const Bytes& content) {
    return der(0x04U, content);
}

const Bytes kOidPkcs7SignedData{
    0x2aU, 0x86U, 0x48U, 0x86U, 0xf7U, 0x0dU, 0x01U, 0x07U, 0x02U,
};

const Bytes kOidPkcs7Data{
    0x2aU, 0x86U, 0x48U, 0x86U, 0xf7U, 0x0dU, 0x01U, 0x07U, 0x01U,
};

const Bytes kOidAlgorithm{
    0x2aU, 0x86U, 0x48U, 0x86U, 0xf7U, 0x0dU, 0x01U, 0x01U, 0x0bU,
};

Bytes make_pkcs7(bool embedded_content = false, bool include_certificate = true) {
    const Bytes null_parameters = der(0x05U, Bytes{});
    const Bytes algorithm = der_sequence({der_oid(kOidAlgorithm), null_parameters});
    const Bytes digest_algorithms = der_set({algorithm});

    std::vector<Bytes> encap_fields{der_oid(kOidPkcs7Data)};
    if (embedded_content) {
        encap_fields.push_back(der(0xa0U, der_octet_string(Bytes{0x99U})));
    }
    const Bytes encap_content = der_sequence(encap_fields);

    const Bytes certificate_set = der(0xa0U, der_sequence({der_integer_one()}));
    const Bytes issuer_and_serial = der_sequence({der_integer_one()});
    const Bytes signer_info = der_sequence({
        der_integer_one(),
        issuer_and_serial,
        algorithm,
        algorithm,
        der_octet_string(Bytes{0x42U}),
    });
    const Bytes signer_infos = der_set({signer_info});

    std::vector<Bytes> signed_fields{
        der_integer_one(),
        digest_algorithms,
        encap_content,
    };
    if (include_certificate) {
        signed_fields.push_back(certificate_set);
    }
    signed_fields.push_back(signer_infos);
    const Bytes signed_data = der_sequence(signed_fields);
    return der_sequence({
        der_oid(kOidPkcs7SignedData),
        der(0xa0U, signed_data),
    });
}

void append_u16_le(Bytes& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
}

void append_u32_le(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffU));
}

Bytes make_authentication(const Bytes& timestamp,
                          const Bytes& certificate,
                          const Bytes& new_data) {
    Bytes output = timestamp;
    append_u32_le(output, static_cast<std::uint32_t>(certificate.size() + 24U));
    append_u16_le(output, 0x0200U);
    append_u16_le(output, 0x0ef1U);
    output.insert(output.end(), kEfiCertPkcs7Guid.bytes.begin(), kEfiCertPkcs7Guid.bytes.end());
    output.insert(output.end(), certificate.begin(), certificate.end());
    output.insert(output.end(), new_data.begin(), new_data.end());
    return output;
}

Bytes make_authentication(const EfiTime& timestamp,
                          const Bytes& certificate,
                          const Bytes& new_data) {
    return make_authentication(make_time_bytes(timestamp), certificate, new_data);
}

Bytes make_signature_list(const Guid& type,
                          const std::vector<Bytes>& entries,
                          const Bytes& header = Bytes{}) {
    Bytes payload = header;
    for (const Bytes& entry : entries) {
        payload.insert(payload.end(), entry.begin(), entry.end());
    }
    const std::size_t entry_size = entries.empty() ? 0U : entries.front().size();
    const std::size_t list_size = 28U + payload.size();

    Bytes output;
    output.insert(output.end(), type.bytes.begin(), type.bytes.end());
    append_u32_le(output, static_cast<std::uint32_t>(list_size));
    append_u32_le(output, static_cast<std::uint32_t>(header.size()));
    append_u32_le(output, static_cast<std::uint32_t>(entry_size));
    output.insert(output.end(), payload.begin(), payload.end());
    return output;
}

Sha256Digest digest_of(std::uint8_t value) {
    Sha256Digest digest{};
    digest.fill(value);
    return digest;
}

Bytes digest_bytes(std::uint8_t value) {
    const Sha256Digest digest = digest_of(value);
    return Bytes(digest.begin(), digest.end());
}

Bytes make_sha256_list(std::initializer_list<Sha256Digest> digests) {
    std::vector<Bytes> entries;
    for (const Sha256Digest& digest : digests) {
        entries.emplace_back(digest.begin(), digest.end());
    }
    return make_signature_list(kEfiCertSha256Guid, entries);
}

Bytes make_x509_list(const Bytes& certificate) {
    return make_signature_list(kEfiCertX509Guid, {certificate});
}

Bytes make_x509_sha256_list(const Sha256Digest& tbs_hash, const EfiTime& revocation_time) {
    Bytes entry;
    entry.insert(entry.end(), kEfiCertSha256Guid.bytes.begin(), kEfiCertSha256Guid.bytes.end());
    entry.insert(entry.end(), tbs_hash.begin(), tbs_hash.end());
    const Bytes time = make_time_bytes(revocation_time);
    entry.insert(entry.end(), time.begin(), time.end());
    return make_signature_list(kEfiCertX509Sha256Guid, {entry});
}

SignerIdentity signer_from_sha256(std::uint8_t digest_value) {
    SignerIdentity signer;
    signer.certificate_sha256 = digest_of(digest_value);
    signer.has_certificate_sha256 = true;
    return signer;
}

SignerIdentity signer_from_certificate(Bytes certificate) {
    SignerIdentity signer;
    signer.certificate_der = std::move(certificate);
    return signer;
}

struct CallbackState {
    SignatureVerification outcome;
    Bytes signed_data;
    std::size_t calls = 0;
    Pkcs7Info pkcs7;
};

VerifyCallback make_callback(CallbackState& state) {
    return [&state](const SignatureVerificationRequest& request) {
        ++state.calls;
        state.signed_data = copy_bytes(request.signed_data);
        state.pkcs7 = request.pkcs7;
        return state.outcome;
    };
}

const Guid& vendor_for(VariableRole role) {
    return (role == VariableRole::Db || role == VariableRole::Dbx)
               ? kImageSecurityDatabaseGuid
               : kGlobalVariableGuid;
}

Result<AppliedUpdate> apply_update(VariableStore& store,
                                   VariableRole role,
                                   const EfiTime& timestamp,
                                   const Bytes& certificate,
                                   const Bytes& new_data,
                                   std::uint32_t attributes,
                                   CallbackState& callback_state) {
    const Bytes authentication = make_authentication(timestamp, certificate, new_data);
    const VerifyCallback callback = make_callback(callback_state);
    return store.apply(variable_name_utf16le(role),
                       vendor_for(role),
                       attributes,
                       view_of(authentication),
                       callback);
}

void test_strict_time_validation() {
    const EfiTime leap = make_time(2024U, 2U, 29U, 23U, 59U, 59U);
    const auto parsed = parse_efi_time(view_of(make_time_bytes(leap)));
    CHECK(parsed.ok());
    CHECK(parsed.value == leap);

    EfiTime bad_leap = make_time(2023U, 2U, 29U);
    Bytes bad_leap_bytes = make_time_bytes(leap);
    bad_leap_bytes[0U] = static_cast<std::uint8_t>(bad_leap.year & 0xffU);
    bad_leap_bytes[1U] = static_cast<std::uint8_t>((bad_leap.year >> 8U) & 0xffU);
    const auto bad_leap_result = parse_efi_time(view_of(bad_leap_bytes));
    CHECK(!bad_leap_result.ok());
    CHECK(bad_leap_result.status.code == ErrorCode::InvalidTime);

    Bytes nonzero_timezone = make_time_bytes(leap);
    nonzero_timezone[12U] = 0x01U;
    const auto timezone_result = parse_efi_time(view_of(nonzero_timezone));
    CHECK(!timezone_result.ok());
    CHECK(timezone_result.status.code == ErrorCode::NonCanonicalTime);

    Bytes nonzero_nanoseconds = make_time_bytes(leap);
    nonzero_nanoseconds[8U] = 0x01U;
    const auto nanosecond_result = parse_efi_time(view_of(nonzero_nanoseconds));
    CHECK(!nanosecond_result.ok());
    CHECK(nanosecond_result.status.code == ErrorCode::NonCanonicalTime);

    Bytes nonzero_pad = make_time_bytes(leap);
    nonzero_pad[7U] = 0x01U;
    const auto pad_result = parse_efi_time(view_of(nonzero_pad));
    CHECK(!pad_result.ok());
    CHECK(pad_result.status.code == ErrorCode::NonCanonicalTime);
}

void test_authentication_header_validation() {
    const Bytes certificate = make_pkcs7();
    const Bytes new_data = make_sha256_list({digest_of(0x10U)});
    const EfiTime timestamp = make_time(2025U, 1U, 2U, 3U, 4U, 5U);
    const Bytes authentication = make_authentication(timestamp, certificate, new_data);

    const auto descriptor = parse_authentication_2(view_of(authentication));
    CHECK(descriptor.ok());
    CHECK(descriptor.value.timestamp == timestamp);
    CHECK(descriptor.value.certificate.size == certificate.size());
    CHECK(copy_bytes(descriptor.value.certificate) == certificate);
    CHECK(copy_bytes(descriptor.value.new_data) == new_data);

    Bytes wrong_revision = authentication;
    wrong_revision[20U] = 0x01U;
    const auto revision_result = parse_authentication_2(view_of(wrong_revision));
    CHECK(!revision_result.ok());

    Bytes wrong_type = authentication;
    wrong_type[22U] = 0x00U;
    const auto type_result = parse_authentication_2(view_of(wrong_type));
    CHECK(!type_result.ok());

    Bytes bad_length = authentication;
    bad_length[16U] = 0xffU;
    bad_length[17U] = 0xffU;
    bad_length[18U] = 0xffU;
    bad_length[19U] = 0x7fU;
    const auto length_result = parse_authentication_2(view_of(bad_length));
    CHECK(!length_result.ok());
}

void test_strict_der_and_pkcs7() {
    const Bytes valid = make_pkcs7();
    const auto parsed = parse_pkcs7_content_info(view_of(valid));
    CHECK(parsed.ok());
    CHECK(!parsed.value.signed_data.empty());
    CHECK(!parsed.value.signer_infos.empty());

    const Bytes without_certificate = make_pkcs7(false, false);
    const auto without_certificate_result = parse_pkcs7_content_info(view_of(without_certificate));
    CHECK(without_certificate_result.ok());

    Bytes indefinite = valid;
    indefinite[1U] = 0x80U;
    const auto indefinite_result = parse_pkcs7_content_info(view_of(indefinite));
    CHECK(!indefinite_result.ok());
    CHECK(indefinite_result.status.code == ErrorCode::IndefiniteLength);

    const Bytes nonminimal = Bytes{0x30U, 0x81U, 0x03U, 0x02U, 0x01U, 0x01U};
    const auto nonminimal_result = parse_pkcs7_content_info(view_of(nonminimal));
    CHECK(!nonminimal_result.ok());
    CHECK(nonminimal_result.status.code == ErrorCode::NonMinimalDer);

    const Bytes embedded = make_pkcs7(true);
    const auto embedded_result = parse_pkcs7_content_info(view_of(embedded));
    CHECK(!embedded_result.ok());
    CHECK(embedded_result.status.code == ErrorCode::EmbeddedContent);

    Bytes trailing = valid;
    trailing.push_back(0x00U);
    const auto trailing_result = parse_pkcs7_content_info(view_of(trailing));
    CHECK(!trailing_result.ok());
}

void test_signature_list_types_and_shapes() {
    const Sha256Digest tbs_hash = digest_of(0x44U);
    const Bytes certificate = der_sequence({der_integer_one()});
    const Bytes all_types = concat({
        make_sha256_list({digest_of(0x11U)}),
        make_x509_list(certificate),
        make_x509_sha256_list(tbs_hash, make_time(2025U, 2U, 3U)),
    });
    const auto parsed = parse_signature_lists(view_of(all_types));
    CHECK(parsed.ok());
    CHECK(parsed.value.lists.size() == 3U);
    CHECK(parsed.value.signature_count == 3U);

    Bytes wrong_size = make_sha256_list({digest_of(0x11U)});
    wrong_size[24U] = static_cast<std::uint8_t>(31U);
    const auto wrong_size_result = parse_signature_lists(view_of(wrong_size));
    CHECK(!wrong_size_result.ok());

    Guid unsupported{};
    unsupported.bytes[0U] = 0x7fU;
    const Bytes unsupported_list = make_signature_list(unsupported, {Bytes(32U, 0x01U)});
    const auto unsupported_result = parse_signature_lists(view_of(unsupported_list));
    CHECK(!unsupported_result.ok());
    CHECK(unsupported_result.status.code == ErrorCode::UnsupportedSignatureType);

    const Bytes empty_list = make_signature_list(kEfiCertSha256Guid, {}, Bytes{});
    const auto empty_result = parse_signature_lists(view_of(empty_list));
    CHECK(!empty_result.ok());

    const Bytes constructed_octet = der_sequence({
        der(0x24U, der_octet_string(Bytes{0x01U})),
    });
    const Bytes constructed_octet_list = make_x509_list(constructed_octet);
    const auto constructed_octet_result = parse_signature_lists(view_of(constructed_octet_list));
    CHECK(!constructed_octet_result.ok());
}

void test_normal_update_and_signed_payload() {
    VariableStore store;
    const Sha256Digest signer_digest = digest_of(0x21U);
    const EfiTime old_time = make_time(2024U, 1U, 1U);
    CHECK(store.seed(VariableRole::Pk, old_time, view_of(make_sha256_list({signer_digest}))).ok());

    const Bytes new_pk = make_sha256_list({digest_of(0x31U)});
    const Bytes certificate = make_pkcs7();
    const EfiTime new_time = make_time(2025U, 1U, 1U);
    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_sha256(0x21U));

    const std::uint32_t attributes = kEfiVariableNonVolatile |
                                     kEfiVariableBootServiceAccess |
                                     kEfiVariableRuntimeAccess |
                                     kEfiVariableTimeBasedAuthenticatedWriteAccess;
    const auto applied = apply_update(store,
                                      VariableRole::Pk,
                                      new_time,
                                      certificate,
                                      new_pk,
                                      attributes,
                                      callback_state);
    CHECK(applied.ok());
    if (!applied.ok()) {
        return;
    }
    CHECK(applied.value.role == VariableRole::Pk);
    CHECK(applied.value.timestamp == new_time);
    CHECK(applied.value.data == new_pk);
    CHECK(store.get(VariableRole::Pk).present);
    CHECK(store.get(VariableRole::Pk).data == new_pk);
    CHECK(store.get(VariableRole::Pk).timestamp == new_time);
    CHECK(callback_state.calls == 1U);
    CHECK(!callback_state.pkcs7.content_info.empty());

    const auto expected_signed = build_signed_payload(variable_name_utf16le(VariableRole::Pk),
                                                      kGlobalVariableGuid,
                                                      attributes,
                                                      new_time,
                                                      view_of(new_pk));
    CHECK(expected_signed.ok());
    CHECK(callback_state.signed_data == expected_signed.value);
    CHECK(callback_state.signed_data.size() ==
          variable_name_utf16le(VariableRole::Pk).size() + 16U + 4U + 16U + new_pk.size());
}

void test_append_merge_dedup_and_monotonic_time() {
    VariableStore store;
    const EfiTime old_time = make_time(2024U, 6U, 1U);
    CHECK(store.seed(VariableRole::Pk, old_time, view_of(make_sha256_list({digest_of(0x21U)}))).ok());

    const Bytes old_dbx = make_sha256_list({digest_of(0xa1U), digest_of(0xa2U)});
    CHECK(store.seed(VariableRole::Dbx, old_time, view_of(old_dbx)).ok());

    const Bytes additions = make_sha256_list({digest_of(0xa2U), digest_of(0xa3U)});
    const EfiTime new_time = make_time(2025U, 6U, 1U);
    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_sha256(0x21U));
    const std::uint32_t attributes = kEfiVariableNonVolatile |
                                     kEfiVariableBootServiceAccess |
                                     kEfiVariableRuntimeAccess |
                                     kEfiVariableTimeBasedAuthenticatedWriteAccess |
                                     kEfiVariableAppendWrite;

    const auto applied = apply_update(store,
                                      VariableRole::Dbx,
                                      new_time,
                                      make_pkcs7(),
                                      additions,
                                      attributes,
                                      callback_state);
    CHECK(applied.ok());
    if (!applied.ok()) {
        return;
    }
    CHECK(applied.value.appended);
    const auto merged = parse_signature_lists(view_of(applied.value.data));
    CHECK(merged.ok());
    CHECK(merged.value.signature_count == 3U);
    CHECK(merged.value.lists.size() == 1U);
    if (merged.ok() && !merged.value.lists.empty()) {
        const auto& entries = merged.value.lists[0U].signatures;
        CHECK(entries.size() == 3U);
        CHECK(copy_bytes(entries[0U].bytes) == digest_bytes(0xa1U));
        CHECK(copy_bytes(entries[1U].bytes) == digest_bytes(0xa2U));
        CHECK(copy_bytes(entries[2U].bytes) == digest_bytes(0xa3U));
    }

    const auto expected_signed = build_signed_payload(variable_name_utf16le(VariableRole::Dbx),
                                                      kImageSecurityDatabaseGuid,
                                                      attributes,
                                                      new_time,
                                                      view_of(additions));
    CHECK(expected_signed.ok());
    CHECK(callback_state.signed_data == expected_signed.value);

    const Bytes before_rollback = store.get(VariableRole::Dbx).data;
    CallbackState rollback_callback;
    rollback_callback.outcome.valid = true;
    rollback_callback.outcome.verified_signers.push_back(signer_from_sha256(0x21U));
    const auto rollback = apply_update(store,
                                       VariableRole::Dbx,
                                       new_time,
                                       make_pkcs7(),
                                       make_sha256_list({digest_of(0xa4U)}),
                                       attributes,
                                       rollback_callback);
    CHECK(!rollback.ok());
    CHECK(rollback.status.code == ErrorCode::Rollback);
    CHECK(store.get(VariableRole::Dbx).data == before_rollback);

    CallbackState older_callback;
    older_callback.outcome.valid = true;
    older_callback.outcome.verified_signers.push_back(signer_from_sha256(0x21U));
    const auto older = apply_update(store,
                                    VariableRole::Dbx,
                                    make_time(2023U, 1U, 1U),
                                    make_pkcs7(),
                                    make_sha256_list({digest_of(0xa4U)}),
                                    attributes,
                                    older_callback);
    CHECK(!older.ok());
    CHECK(older.status.code == ErrorCode::Rollback);
    CHECK(store.get(VariableRole::Dbx).data == before_rollback);
}

void test_kek_cannot_update_pk() {
    VariableStore store;
    const EfiTime old_time = make_time(2024U, 1U, 1U);
    CHECK(store.seed(VariableRole::Pk, old_time, view_of(make_sha256_list({digest_of(0x21U)}))).ok());
    CHECK(store.seed(VariableRole::Kek, old_time, view_of(make_sha256_list({digest_of(0x22U)}))).ok());

    const Bytes old_pk = store.get(VariableRole::Pk).data;
    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_sha256(0x22U));
    const auto applied = apply_update(store,
                                      VariableRole::Pk,
                                      make_time(2025U, 1U, 1U),
                                      make_pkcs7(),
                                      make_sha256_list({digest_of(0x33U)}),
                                      kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                      callback_state);
    CHECK(!applied.ok());
    CHECK(applied.status.code == ErrorCode::AuthorizationDenied);
    CHECK(store.get(VariableRole::Pk).data == old_pk);
    CHECK(store.get(VariableRole::Pk).timestamp == old_time);
}

void test_db_signer_can_update_dbx() {
    VariableStore store;
    const EfiTime old_time = make_time(2024U, 1U, 1U);
    CHECK(store.seed(VariableRole::Pk, old_time, view_of(make_sha256_list({digest_of(0x21U)}))).ok());
    CHECK(store.seed(VariableRole::Db, old_time, view_of(make_sha256_list({digest_of(0x23U)}))).ok());
    CHECK(store.seed(VariableRole::Dbx, old_time, view_of(make_sha256_list({digest_of(0xa1U)}))).ok());

    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_sha256(0x23U));
    const auto applied = apply_update(store,
                                      VariableRole::Dbx,
                                      make_time(2025U, 1U, 1U),
                                      make_pkcs7(),
                                      make_sha256_list({digest_of(0xa2U)}),
                                      kEfiVariableTimeBasedAuthenticatedWriteAccess |
                                          kEfiVariableAppendWrite,
                                      callback_state);
    CHECK(applied.ok());
}

void test_append_x509_variable_length_entries() {
    VariableStore store;
    const EfiTime old_time = make_time(2024U, 1U, 1U);
    const Bytes signer_certificate = der_sequence({der_integer_one()});
    const Bytes old_certificate = der_sequence({der_octet_string(Bytes{0x01U})});
    const Bytes new_certificate = der_sequence({der_octet_string(Bytes{0x02U, 0x03U, 0x04U})});

    CHECK(store.seed(VariableRole::Pk,
                     old_time,
                     view_of(make_x509_list(signer_certificate)))
              .ok());
    CHECK(store.seed(VariableRole::Dbx,
                     old_time,
                     view_of(make_x509_list(old_certificate)))
              .ok());

    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_certificate(signer_certificate));
    const auto applied = apply_update(store,
                                      VariableRole::Dbx,
                                      make_time(2025U, 1U, 1U),
                                      make_pkcs7(),
                                      make_x509_list(new_certificate),
                                      kEfiVariableTimeBasedAuthenticatedWriteAccess |
                                          kEfiVariableAppendWrite,
                                      callback_state);
    CHECK(applied.ok());
    if (!applied.ok()) {
        return;
    }
    const auto merged = parse_signature_lists(view_of(applied.value.data));
    CHECK(merged.ok());
    CHECK(merged.value.signature_count == 2U);
    CHECK(merged.value.lists.size() == 2U);
}

void test_invalid_timestamp_update_is_rejected() {
    VariableStore store;
    const EfiTime old_time = make_time(2024U, 3U, 1U);
    CHECK(store.seed(VariableRole::Pk, old_time, view_of(make_sha256_list({digest_of(0x21U)}))).ok());

    Bytes invalid_leap = make_time_bytes(make_time(2024U, 2U, 29U));
    invalid_leap[0U] = static_cast<std::uint8_t>(2023U & 0xffU);
    invalid_leap[1U] = static_cast<std::uint8_t>((2023U >> 8U) & 0xffU);
    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_sha256(0x21U));
    const Bytes authentication = make_authentication(invalid_leap,
                                                      make_pkcs7(),
                                                      make_sha256_list({digest_of(0x31U)}));
    const VerifyCallback callback = make_callback(callback_state);
    const auto invalid_time = store.apply(variable_name_utf16le(VariableRole::Pk),
                                          kGlobalVariableGuid,
                                          kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                          view_of(authentication),
                                          callback);
    CHECK(!invalid_time.ok());
    CHECK(invalid_time.status.code == ErrorCode::InvalidTime);
    CHECK(callback_state.calls == 0U);

    Bytes bad_timezone = make_time_bytes(make_time(2025U, 1U, 1U));
    bad_timezone[12U] = 0x01U;
    const Bytes timezone_authentication = make_authentication(bad_timezone,
                                                              make_pkcs7(),
                                                              make_sha256_list({digest_of(0x31U)}));
    const auto bad_timezone_result = store.apply(variable_name_utf16le(VariableRole::Pk),
                                                 kGlobalVariableGuid,
                                                 kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                                 view_of(timezone_authentication),
                                                 callback);
    CHECK(!bad_timezone_result.ok());
    CHECK(bad_timezone_result.status.code == ErrorCode::NonCanonicalTime);
    CHECK(store.get(VariableRole::Pk).timestamp == old_time);
}

void test_ber_indefinite_and_trailing_garbage_rejected() {
    VariableStore store;
    const EfiTime old_time = make_time(2024U, 1U, 1U);
    const Bytes old_pk = make_sha256_list({digest_of(0x21U)});
    CHECK(store.seed(VariableRole::Pk, old_time, view_of(old_pk)).ok());

    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_sha256(0x21U));

    Bytes indefinite_certificate = make_pkcs7();
    indefinite_certificate[1U] = 0x80U;
    const auto indefinite = apply_update(store,
                                         VariableRole::Pk,
                                         make_time(2025U, 1U, 1U),
                                         indefinite_certificate,
                                         make_sha256_list({digest_of(0x31U)}),
                                         kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                         callback_state);
    CHECK(!indefinite.ok());
    CHECK(indefinite.status.code == ErrorCode::IndefiniteLength);
    CHECK(store.get(VariableRole::Pk).data == old_pk);

    Bytes trailing_certificate = make_pkcs7();
    trailing_certificate.push_back(0x00U);
    const auto trailing = apply_update(store,
                                       VariableRole::Pk,
                                       make_time(2025U, 1U, 1U),
                                       trailing_certificate,
                                       make_sha256_list({digest_of(0x31U)}),
                                       kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                       callback_state);
    CHECK(!trailing.ok());
    CHECK(trailing.status.code == ErrorCode::InvalidDer);
    CHECK(store.get(VariableRole::Pk).data == old_pk);
}

void test_dbx_truncation_attack_rejected() {
    VariableStore store;
    const EfiTime old_time = make_time(2024U, 1U, 1U);
    CHECK(store.seed(VariableRole::Pk, old_time, view_of(make_sha256_list({digest_of(0x21U)}))).ok());
    const Bytes old_dbx = make_sha256_list({digest_of(0xa1U)});
    CHECK(store.seed(VariableRole::Dbx, old_time, view_of(old_dbx)).ok());

    Bytes truncated = make_sha256_list({digest_of(0xa2U)});
    truncated.pop_back();

    CallbackState callback_state;
    callback_state.outcome.valid = true;
    callback_state.outcome.verified_signers.push_back(signer_from_sha256(0x21U));
    const auto applied = apply_update(store,
                                      VariableRole::Dbx,
                                      make_time(2025U, 1U, 1U),
                                      make_pkcs7(),
                                      truncated,
                                      kEfiVariableTimeBasedAuthenticatedWriteAccess |
                                          kEfiVariableAppendWrite,
                                      callback_state);
    CHECK(!applied.ok());
    CHECK(applied.status.code == ErrorCode::Truncated);
    CHECK(store.get(VariableRole::Dbx).data == old_dbx);
    CHECK(store.get(VariableRole::Dbx).timestamp == old_time);
}

void test_x509_and_x509_sha256_trust() {
    const Bytes certificate = der_sequence({der_integer_one()});
    const EfiTime old_time = make_time(2024U, 1U, 1U);

    VariableStore x509_store;
    CHECK(x509_store.seed(VariableRole::Pk, old_time, view_of(make_x509_list(certificate))).ok());
    CallbackState x509_callback;
    x509_callback.outcome.valid = true;
    x509_callback.outcome.verified_signers.push_back(signer_from_certificate(certificate));
    const auto x509_update = apply_update(x509_store,
                                          VariableRole::Kek,
                                          make_time(2025U, 1U, 1U),
                                          make_pkcs7(),
                                          make_sha256_list({digest_of(0x51U)}),
                                          kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                          x509_callback);
    CHECK(x509_update.ok());

    VariableStore x509_sha_store;
    const Sha256Digest tbs_hash = digest_of(0x61U);
    CHECK(x509_sha_store.seed(VariableRole::Pk,
                              old_time,
                              view_of(make_x509_sha256_list(tbs_hash, old_time)))
              .ok());
    SignerIdentity tbs_signer;
    tbs_signer.has_tbs_certificate_sha256 = true;
    tbs_signer.tbs_certificate_sha256 = tbs_hash;
    CallbackState x509_sha_callback;
    x509_sha_callback.outcome.valid = true;
    x509_sha_callback.outcome.verified_signers.push_back(tbs_signer);
    const auto x509_sha_update = apply_update(x509_sha_store,
                                              VariableRole::Kek,
                                              make_time(2025U, 1U, 1U),
                                              make_pkcs7(),
                                              make_sha256_list({digest_of(0x52U)}),
                                              kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                              x509_sha_callback);
    CHECK(x509_sha_update.ok());
}

void test_initial_pk_enrollment_policy() {
    const EfiTime enrollment_time = make_time(2025U, 1U, 1U);

    VariableStore closed_store;
    CallbackState closed_callback;
    closed_callback.outcome.valid = true;
    closed_callback.outcome.verified_signers.push_back(signer_from_sha256(0x71U));
    const auto denied = apply_update(closed_store,
                                     VariableRole::Pk,
                                     enrollment_time,
                                     make_pkcs7(),
                                     make_sha256_list({digest_of(0x71U)}),
                                     kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                     closed_callback);
    CHECK(!denied.ok());
    CHECK(denied.status.code == ErrorCode::AuthorizationDenied);

    VariableStore open_store(true);
    CallbackState open_callback;
    open_callback.outcome.valid = true;
    open_callback.outcome.verified_signers.push_back(signer_from_sha256(0x71U));
    const auto allowed = apply_update(open_store,
                                      VariableRole::Pk,
                                      enrollment_time,
                                      make_pkcs7(),
                                      make_sha256_list({digest_of(0x71U)}),
                                      kEfiVariableTimeBasedAuthenticatedWriteAccess,
                                      open_callback);
    CHECK(allowed.ok());
}

void run_test(const char* name, void (*test)()) {
    const int before = g_failures;
    try {
        test();
    } catch (const std::exception& exception) {
        std::cerr << name << ": unexpected exception: " << exception.what() << '\n';
        ++g_failures;
    } catch (...) {
        std::cerr << name << ": unexpected non-standard exception\n";
        ++g_failures;
    }
    if (g_failures == before) {
        std::cout << "PASS " << name << '\n';
    } else {
        std::cout << "FAIL " << name << '\n';
    }
}

}  // namespace

int main() {
    run_test("strict_time_validation", test_strict_time_validation);
    run_test("authentication_header_validation", test_authentication_header_validation);
    run_test("strict_der_and_pkcs7", test_strict_der_and_pkcs7);
    run_test("signature_list_types_and_shapes", test_signature_list_types_and_shapes);
    run_test("normal_update_and_signed_payload", test_normal_update_and_signed_payload);
    run_test("append_merge_dedup_and_monotonic_time", test_append_merge_dedup_and_monotonic_time);
    run_test("kek_cannot_update_pk", test_kek_cannot_update_pk);
    run_test("db_signer_can_update_dbx", test_db_signer_can_update_dbx);
    run_test("append_x509_variable_length_entries", test_append_x509_variable_length_entries);
    run_test("invalid_timestamp_update_is_rejected", test_invalid_timestamp_update_is_rejected);
    run_test("ber_indefinite_and_trailing_garbage_rejected",
             test_ber_indefinite_and_trailing_garbage_rejected);
    run_test("dbx_truncation_attack_rejected", test_dbx_truncation_attack_rejected);
    run_test("x509_and_x509_sha256_trust", test_x509_and_x509_sha256_trust);
    run_test("initial_pk_enrollment_policy", test_initial_pk_enrollment_policy);

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All UEFI authenticated-variable tests passed\n";
    return 0;
}
