#pragma once

#include "felica/frames.hpp"
#include "felica/protocol.hpp"

#include <cstdint>
#include <map>
#include <vector>

namespace felica {

class CardEmulator {
public:
    enum class State {
        Idle,
        Auth1Done,
        Authenticated
    };

    struct ServiceRecord {
        std::uint16_t service_code = 0;
        std::map<std::uint16_t, Block> blocks;
    };

    struct Config {
        Idm idm{};
        Key master_key{};
        std::vector<ServiceRecord> services;
        std::uint32_t initial_wcnt = 0;
        unsigned failure_threshold = 3;
        std::uint64_t timeout_ms = 5000;
    };

    explicit CardEmulator(Config config);

    FrameResult<Authentication1Response> processAuthentication1(
        const Authentication1& request,
        std::uint64_t now_ms);

    FrameResult<Authentication2Response> processAuthentication2(
        const Authentication2& request,
        std::uint64_t now_ms);

    FrameResult<ReadWithMACResponse> processReadWithMAC(
        const ReadWithMAC& request,
        std::uint64_t now_ms);

    FrameResult<WriteWithMACResponse> processWriteWithMAC(
        const WriteWithMAC& request,
        std::uint64_t now_ms);

    Status tick(std::uint64_t now_ms);
    void reset() noexcept;

    State state() const noexcept { return state_; }
    bool isAuthenticated() const noexcept { return state_ == State::Authenticated; }
    bool sessionKeysZeroed() const noexcept;
    std::uint32_t writeCounter() const noexcept { return wcnt_; }
    bool writeCounterExhausted() const noexcept { return wcnt_exhausted_; }
    const Idm& idm() const noexcept { return idm_; }

    const Block* findBlock(std::uint16_t service_code, std::uint16_t block_number) const;

private:
    const ServiceRecord* findService(std::uint16_t service_code) const noexcept;
    ServiceRecord* findService(std::uint16_t service_code) noexcept;
    bool serviceAuthorized(std::uint16_t service_code) const noexcept;

    Status expireIfNeeded(std::uint64_t now_ms);
    Status recordFailure(ErrorCode primary_error);
    void touch(std::uint64_t now_ms) noexcept;

    Idm idm_{};
    Key master_key_{};
    std::map<std::uint16_t, ServiceRecord> services_;
    unsigned failure_threshold_ = 3;
    std::uint64_t timeout_ms_ = 5000;

    State state_ = State::Idle;
    unsigned consecutive_failures_ = 0;
    std::uint64_t last_activity_ms_ = 0;

    std::vector<std::uint16_t> session_services_;
    Challenge m1c_{};
    Challenge m2c_{};
    SessionKeys keys_{};
    Block m2r_{};
    Block m3c_{};

    std::uint32_t wcnt_ = 0;
    bool wcnt_exhausted_ = false;
};

}  // namespace felica
