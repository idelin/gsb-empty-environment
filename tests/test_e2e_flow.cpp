#include "test_framework.hpp"

#include "u2f_fixtures.hpp"

#include "u2f/u2f.hpp"

#include <cstdint>
#include <string>

using namespace u2ftest;
using namespace u2ftest::fixtures;

// End-to-end credential lifecycle through the public API: registration yields
// the user public key and key handle that the authentication step later uses
// to look up the credential and enforce counter monotonicity.
U2F_TEST("end-to-end: register credential then authenticate with stored key") {
    const std::string app_id = "https://zero-trust.example/appid";
    const std::string origin = "https://zero-trust.example";
    const std::string challenge = challenge_string();
    const std::vector<uint8_t> key_handle = deterministic_key_handle(72, 0x5A);

    RegistrationParameters reg_params{
        /*app_id=*/app_id,
        /*origin=*/origin,
        /*challenge=*/challenge,
        /*key_handle=*/key_handle,
        /*user_private=*/kUserPrivateKey,
        /*attestation_private=*/kAttestationPrivateKey};

    RegistrationFixture registration = build_registration_fixture(reg_params);
    u2f::RegistrationOptions reg_options = registration_options(registration);
    reg_options.app_id = app_id;
    reg_options.expected_challenge = challenge;
    reg_options.expected_origin = origin;

    const u2f::RegistrationResult reg_result =
        u2f::verify_registration(u2f::Bytes(registration.frame), registration.client_data,
                                 reg_options);
    CHECK_TRUE(reg_result.ok());
    CHECK_TRUE(reg_result.signature_valid);
    CHECK_EQ(reg_result.key_handle, key_handle);
    CHECK_EQ(reg_result.user_public_key.bytes[0], uint8_t(0x04));

    // The authentication request is bound to the same challenge/origin/appId
    // and the server stores the registered user public key and last counter.
    AuthenticationParameters auth_params{
        /*app_id=*/app_id,
        /*origin=*/origin,
        /*challenge=*/challenge,
        /*counter=*/3,
        /*user_private=*/kUserPrivateKey};
    AuthenticationFixture authentication = build_authentication_fixture(auth_params);

    u2f::AuthenticationOptions auth_options;
    auth_options.app_id = app_id;
    auth_options.expected_challenge = challenge;
    auth_options.expected_origin = origin;
    auth_options.registered_public_key = &reg_result.user_public_key;
    auth_options.last_counter = 0;
    auth_options.verify = &p256::library_verify_callback;

    const u2f::AuthenticationResult auth_result =
        u2f::verify_authentication(u2f::Bytes(authentication.frame),
                                   authentication.client_data, auth_options);
    CHECK_TRUE(auth_result.ok());
    CHECK_TRUE(auth_result.signature_valid);
    CHECK_EQ(auth_result.next_counter, 3u);

    // A second assertion with the same counter after persistence is a replay.
    auth_options.last_counter = auth_result.next_counter;
    const u2f::AuthenticationResult replay =
        u2f::verify_authentication(u2f::Bytes(authentication.frame),
                                  authentication.client_data, auth_options);
    CHECK_FALSE(replay.ok());
    CHECK_TRUE(replay.clone_detected);
    CHECK_EQ(replay.error, u2f::Error::CounterEqualReplay);
}
