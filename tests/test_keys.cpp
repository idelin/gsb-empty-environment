#include "test_framework.hpp"

#include "isa100/keys.hpp"

using namespace isa100;
using namespace isa100_test;

TEST_CASE(required_key_role_maps_frame_classes) {
    CHECK(required_key_role(FrameClass::JoinRequest) == KeyRole::Join);
    CHECK(required_key_role(FrameClass::JoinResponse) == KeyRole::Join);
    CHECK(required_key_role(FrameClass::KeyManagement) == KeyRole::Master);
    CHECK(required_key_role(FrameClass::SessionData) == KeyRole::Session);
    CHECK(required_key_role(FrameClass::ControlCommand) == KeyRole::Session);
    CHECK_EQ(std::string(key_role_name(KeyRole::Join)), "JoinKey");
    CHECK_EQ(std::string(key_role_name(KeyRole::Master)), "MasterKey");
    CHECK_EQ(std::string(key_role_name(KeyRole::Session)), "SessionKey");
}

TEST_CASE(key_store_enforces_role_scoped_lookup) {
    KeyStore store;
    const auto join_key = hex16("101112131415161718191a1b1c1d1e1f");
    const auto master_key = hex16("202122232425262728292a2b2c2d2e2f");
    const auto session_key = hex16("303132333435363738393a3b3c3d3e3f");

    store.add(KeyCredential::join_key(1, join_key, "device-join"));
    store.add(KeyCredential::master_key(2, master_key, "network-master"));
    store.add(KeyCredential::session_key(3, session_key, "peer-session"));
    CHECK_EQ(store.size(), 3u);

    CHECK(store.find(KeyRole::Join, 1, ByteSpan{}) != nullptr);
    CHECK(store.find(KeyRole::Master, 2, ByteSpan{}) != nullptr);
    CHECK(store.find(KeyRole::Session, 3, ByteSpan{}) != nullptr);

    // A Join Key index must never satisfy a Session/Master lookup.
    CHECK(store.find(KeyRole::Session, 1, ByteSpan{}) == nullptr);
    CHECK(store.find(KeyRole::Master, 1, ByteSpan{}) == nullptr);
    CHECK(store.find(KeyRole::Join, 2, ByteSpan{}) == nullptr);

    // ID-only lookup still reveals the low-privilege credential so the
    // engine can emit a precise KeyRoleViolation.
    const KeyCredential* by_id = store.find_by_id(1, ByteSpan{});
    CHECK(by_id != nullptr);
    CHECK(by_id->role == KeyRole::Join);
    CHECK(by_id->key == join_key);

    CHECK(store.find_by_id(99, ByteSpan{}) == nullptr);
}

TEST_CASE(key_store_matches_key_source) {
    KeyStore store;
    KeyCredential credential = KeyCredential::session_key(7, hex16("404142434445464748494a4b4c4d4e4f"));
    credential.key_source = hex_decode("0200000000000001");
    store.add(std::move(credential));

    const Bytes source = hex_decode("0200000000000001");
    CHECK(store.find(KeyRole::Session, 7, ByteSpan(source)) != nullptr);
    CHECK(store.find(KeyRole::Session, 7, ByteSpan{}) == nullptr);
    CHECK(store.find(KeyRole::Session, 8, ByteSpan(source)) == nullptr);

    const Bytes other_source = hex_decode("0200000000000002");
    CHECK(store.find_by_id(7, ByteSpan(other_source)) == nullptr);
}
