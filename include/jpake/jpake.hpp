#pragma once

#include "jpake/codec.hpp"
#include "jpake/p256.hpp"
#include "jpake/random.hpp"

#include <array>
#include <string>

namespace jpake {

enum class Role {
    Initiator,  // J-PAKE U: owns G1 = x1*G and G2 = x2*G
    Responder   // J-PAKE V: owns G3 = x3*G and G4 = x4*G
};

enum class SessionState {
    Init,
    Round1Sent,
    Round2Sent,
    KeyDerived,
    Confirmed,
    Locked
};

const char* session_state_name(SessionState state) noexcept;

struct SchnorrProof {
    Point commitment;  // V = v * base
    U256 response;      // r = v - secret * h mod n
};

SchnorrProof sign_schnorr(const Point& base, const Point& public_key,
                          const U256& secret, std::string_view identity,
                          const RandomBytes& random_source);

bool verify_schnorr(const Point& base, const Point& public_key,
                     const SchnorrProof& proof, std::string_view identity);

Bytes encode_schnorr_proof(const SchnorrProof& proof);
SchnorrProof decode_schnorr_proof(ByteReader& reader);

struct Round1Entry {
    Point public_point;
    SchnorrProof proof;
};

struct Round1Message {
    std::array<Round1Entry, 2> entries{};

    Bytes encode() const;
    static Round1Message decode(const Bytes& wire);
};

struct Round2Message {
    Point public_point;
    SchnorrProof proof;

    Bytes encode() const;
    static Round2Message decode(const Bytes& wire);
};

struct ConfirmationMessage {
    Sha256Digest tag{};

    Bytes encode() const;
    static ConfirmationMessage decode(const Bytes& wire);
};

struct SessionConfig {
    std::string local_id;
    std::string peer_id;
    std::string password;
    Role role = Role::Initiator;
    RandomBytes random_source;
};

class Session {
public:
    explicit Session(SessionConfig config);
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;

    SessionState state() const noexcept;
    ErrorCode error_code() const noexcept;
    const std::string& error_message() const noexcept;

    Bytes create_round1();
    void receive_round1(const Bytes& wire);

    Bytes create_round2();
    void receive_round2(const Bytes& wire);

    Bytes create_confirmation();
    void receive_confirmation(const Bytes& wire);

    Sha256Digest session_key() const;

    void abort() noexcept;

private:
    void lock_from_failure(const JpakeError& error) noexcept;
    void clear_private_scalars() noexcept;
    void erase_key_material() noexcept;
    void wipe_all_secret_material() noexcept;

    SessionState state_ = SessionState::Init;
    ErrorCode error_code_ = ErrorCode::None;
    std::string error_message_;

    Role role_ = Role::Initiator;
    Bytes local_id_;
    Bytes peer_id_;
    U256 password_scalar_;
    RandomBytes random_source_;

    std::array<Point, 4> transcript_points_{};
    U256 local_first_scalar_;
    U256 local_second_scalar_;
    U256 local_round2_scalar_;

    Point initiator_base_;
    Point responder_base_;
    Point local_base_;
    Point peer_base_;

    Sha256Digest session_key_material_{};
    Sha256Digest confirmation_key_{};
    Sha256Digest outbound_confirmation_tag_{};
    bool has_peer_round1_ = false;
    bool has_outbound_confirmation_ = false;
};

U256 normalize_password_scalar(std::string_view password);

Bytes build_confirmation_message(const Bytes& sender_id, const Bytes& peer_id,
                                 const std::array<Point, 4>& transcript);

}  // namespace jpake
