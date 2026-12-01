#include "ikev2_guard/ikev2_guard.hpp"

#include "sha256.hpp"

#include <chrono>
#include <random>
#include <string>
#include <vector>

namespace ikev2guard {

namespace {

constexpr const char* kBindingDomain = "IKEV2GUARD/COOKIE/v1";

void appendBe16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
  out.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

void appendBe64(std::vector<std::uint8_t>& out, std::uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    out.push_back(static_cast<std::uint8_t>((value >>
                                            static_cast<unsigned>(shift)) &
                                           0xffULL));
  }
}

std::vector<std::uint8_t> buildBindingMessage(const FlowEndpoint& flow,
                                              std::uint64_t initiator_spi) {
  std::vector<std::uint8_t> message;
  const std::string domain = kBindingDomain;
  message.insert(message.end(), domain.begin(), domain.end());
  message.push_back(flow.source_ip.family);
  const std::size_t address_length =
      (flow.source_ip.family == 6) ? 16U : 4U;
  for (std::size_t i = 0; i < address_length; ++i) {
    message.push_back(flow.source_ip.bytes[i]);
  }
  appendBe16(message, flow.source_port);
  appendBe64(message, initiator_spi);
  return message;
}

} // namespace

CookieAuthority::CookieAuthority() {
  std::random_device random_device;
  std::mt19937_64 generator(
      static_cast<std::uint64_t>(random_device()) ^
      static_cast<std::uint64_t>(
          std::chrono::steady_clock::now().time_since_epoch().count()) ^
      reinterpret_cast<std::uintptr_t>(this));
  std::uniform_int_distribution<unsigned int> distribution(0U, 255U);
  for (std::size_t i = 0; i < secret_.size(); ++i) {
    secret_[i] = static_cast<std::uint8_t>(distribution(generator));
  }
}

CookieAuthority::CookieAuthority(std::array<std::uint8_t, 32> secret)
    : secret_(secret) {}

std::vector<std::uint8_t> CookieAuthority::issue(
    const FlowEndpoint& flow, std::uint64_t initiator_spi) const {
  const std::vector<std::uint8_t> message =
      buildBindingMessage(flow, initiator_spi);
  std::vector<std::uint8_t> cookie(kCookieLength);
  crypto::hmacSha256(secret_.data(), secret_.size(), message.data(),
                     message.size(), cookie.data());
  return cookie;
}

CookieAuthority::VerifyStatus CookieAuthority::verify(
    const std::vector<std::uint8_t>& cookie, const FlowEndpoint& flow,
    std::uint64_t initiator_spi) const {
  if (cookie.size() != kCookieLength) {
    return VerifyStatus::WrongLength;
  }
  const std::vector<std::uint8_t> expected = issue(flow, initiator_spi);
  if (crypto::constantTimeEqual(cookie.data(), expected.data(),
                                 kCookieLength)) {
    return VerifyStatus::Valid;
  }
  return VerifyStatus::BadSignature;
}

MessageIdReplayTracker::Decision MessageIdReplayTracker::observe(
    std::uint64_t initiator_spi, std::uint64_t responder_spi,
    std::uint32_t message_id) {
  const Key key{initiator_spi, responder_spi};
  auto iterator = high_water_.find(key);
  if (iterator == high_water_.end()) {
    high_water_.emplace(key, message_id);
    return Decision::Accepted;
  }
  if (message_id <= iterator->second) {
    return Decision::Replayed;
  }
  iterator->second = message_id;
  return Decision::Accepted;
}

void MessageIdReplayTracker::clear() { high_water_.clear(); }

std::size_t MessageIdReplayTracker::trackedSaCount() const {
  return high_water_.size();
}

} // namespace ikev2guard
