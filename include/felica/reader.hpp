#pragma once

#include "felica/frames.hpp"
#include "felica/protocol.hpp"

#include <cstdint>
#include <vector>

namespace felica {

class ReaderSecurityModule {
public:
    enum class State {
        Idle,
        Auth1Sent,
        Authenticated
    };

    struct Config {
        Key master_key{};
        unsigned failure_threshold = 3;
        std::uint64_t timeout_ms = 5000;
        std::uint32_t initial_wcnt = 0;
    };

    explicit ReaderSecurityModule(Config config);

    Status beginAuthentication(const Idm& idm,
                               const std::vector<std::uint16_t>& node_codes,
                               const std::vector<std::uint16_t>& service_codes,
                               std::uint64_t now_ms,
                               Authentication1& out);

    Status beginAuthentication(const Idm& idm,
                               const std::vector<std::uint16_t>& node_codes,
                               const std::vector<std::uint16_t>& service_codes,
                               const Challenge& m1c,
                               const Challenge& m2c,
                               std::uint64_t now_ms,
                               Authentication1& out);

    Status processAuthentication1Response(const Authentication1Response& response,
                                          std::uint64_t now_ms);

    Status buildAuthentication2(std::uint64_t now_ms, Authentication2& out);

    Status processAuthentication2Response(const Authentication2Response& response,
                                          std::uint64_t now_ms);

    Status buildReadWithMAC(std::uint16_t service_code,
                            const std::vector<std::uint16_t>& block_numbers,
                            std::uint64_t now_ms,
                            ReadWithMAC& out);

    Status processReadWithMACResponse(const ReadWithMACResponse& response,
                                      std::uint64_t now_ms,
                                      std::vector<Block>& data);

    Status buildWriteWithMAC(std::uint16_t service_code,
                             std::uint16_t block_number,
                             const Block& data,
                             std::uint64_t now_ms,
                             WriteWithMAC& out);

    Status processWriteWithMACResponse(const WriteWithMACResponse& response,
                                       std::uint64_t now_ms);

    Status tick(std::uint64_t now_ms);
    void abort() noexcept;

    State state() const noexcept { return state_; }
    bool isAuthenticated() const noexcept { return state_ == State::Authenticated; }
    bool sessionKeysPresent() const noexcept { return state_ != State::Idle; }
    bool sessionKeysZeroed() const noexcept;
    bool hasPendingOperation() const noexcept { return pending_kind_ != PendingKind::None; }
    std::uint32_t localWriteCounter() const noexcept { return local_wcnt_; }
    bool writeCounterExhausted() const noexcept { return wcnt_exhausted_; }
    const Idm& currentIdm() const noexcept { return idm_; }
    const Authentication1& authentication1() const noexcept { return authentication1_; }

private:
    enum class PendingKind {
        None,
        Read,
        Write
    };

    struct PendingRead {
        std::uint16_t service_code = 0;
        std::vector<std::uint16_t> blocks;
        std::uint32_t wcnt = 0;
    };

    struct PendingWrite {
        std::uint16_t service_code = 0;
        std::uint16_t block_number = 0;
        std::uint32_t wcnt = 0;
    };

    Status expireIfNeeded(std::uint64_t now_ms);
    Status recordFailure(ErrorCode primary_error);
    void resetToIdle() noexcept;
    void touch(std::uint64_t now_ms) noexcept;
    Status validateServiceForRead(std::uint16_t service_code) const;
    Status validateServiceForWrite(std::uint16_t service_code) const;

    Key master_key_{};
    unsigned failure_threshold_ = 3;
    std::uint64_t timeout_ms_ = 5000;
    std::uint32_t initial_wcnt_ = 0;

    State state_ = State::Idle;
    unsigned consecutive_failures_ = 0;
    std::uint64_t last_activity_ms_ = 0;

    Idm idm_{};
    std::vector<std::uint16_t> node_codes_;
    std::vector<std::uint16_t> service_codes_;
    Challenge m1c_{};
    Challenge m2c_{};
    SessionKeys keys_{};
    Block m2r_{};
    Block m3c_{};
    Authentication1 authentication1_{};
    bool auth1_response_verified_ = false;
    bool auth2_sent_ = false;

    PendingKind pending_kind_ = PendingKind::None;
    PendingRead pending_read_{};
    PendingWrite pending_write_{};

    std::uint32_t local_wcnt_ = 0;
    bool wcnt_exhausted_ = false;
};

}  // namespace felica
