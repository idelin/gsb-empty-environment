// Deterministic randomized robustness driver for the IKEv2 guard. It is not
// a substitution for the unit tests; it feeds mutated/raw bytes through the
// full verification pipeline and asserts that malformed input never causes
// an out-of-bounds access, undefined behavior or an exception escape.

#include "packet_factory.hpp"
#include "ikev2_guard/ikev2_guard.hpp"
#include "parser.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace ikev2guard;
using namespace ikev2test;

namespace {

class Xorshift64 {
public:
  explicit Xorshift64(std::uint64_t seed) : state_(seed == 0U ? 0x9e3779b97f4a7c15ULL : seed) {}

  std::uint64_t next() {
    std::uint64_t x = state_;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state_ = x;
    return x;
  }

  std::uint32_t below(std::uint32_t bound) {
    if (bound == 0U) {
      return 0U;
    }
    return static_cast<std::uint32_t>(next() % static_cast<std::uint64_t>(bound));
  }

  std::uint8_t byte() { return static_cast<std::uint8_t>(next() & 0xffU); }

private:
  std::uint64_t state_;
};

std::vector<std::uint8_t> randomBuffer(Xorshift64& rng, std::size_t max_len) {
  const std::size_t length = static_cast<std::size_t>(rng.below(
      static_cast<std::uint32_t>(max_len + 1U)));
  std::vector<std::uint8_t> buffer(length);
  for (std::uint8_t& value : buffer) {
    value = rng.byte();
  }
  return buffer;
}

std::vector<std::uint8_t> validTemplate(Xorshift64& rng,
                                       const CookieAuthority& authority) {
  const bool with_cookie = (rng.below(2U) == 0U);
  const bool marker = (rng.below(2U) == 0U);
  FlowEndpoint flow;
  flow.source_ip = IpAddress::ipv4(rng.byte(), rng.byte(), rng.byte(),
                                   rng.byte());
  flow.source_port = static_cast<std::uint16_t>(rng.next() & 0xffffU);
  flow.destination_port = marker ? 4500U : 500U;

  const std::uint64_t spi = rng.next();
  std::vector<PayloadSpec> chain;
  if (with_cookie) {
    const std::vector<std::uint8_t> cookie = authority.issue(flow, spi);
    chain.push_back(PayloadSpec{kPayloadNotify, false,
                                buildNotifyBody(kCookieNotifyType, cookie)});
  }
  const bool weak = (rng.below(5U) == 0U);
  ProposalSpec proposal = weak ? ProposalSpec{} : strongIkeProposal();
  if (weak) {
    proposal.transforms.push_back(
        TransformSpec{kTransformEncryption, kEncr3Des, {}});
    proposal.transforms.push_back(
        TransformSpec{kTransformIntegrity, kIntegHmacSha196, {}});
    proposal.transforms.push_back(
        TransformSpec{kTransformDh, kDhModp1024, {}});
  }
  chain.push_back(PayloadSpec{kPayloadSa, false,
                              buildSaBody({proposal})});
  chain.push_back(PayloadSpec{kPayloadKeyExchange, false,
                              buildKeBody(rng.below(3U) == 0U
                                             ? kDhModp1024
                                             : kDhEcp256,
                                          deterministicKeData(rng.byte()))});
  chain.push_back(PayloadSpec{kPayloadNonce, false,
                              buildNonceBody(deterministicNonce(rng.byte()))});

  if (rng.below(2U) == 0U) {
    const std::vector<TsSpec> ts = {ipv4Ts(10, 0, 0, 0, 10, 255, 255, 255)};
    chain.push_back(PayloadSpec{kPayloadTsi, false, buildTsBody(ts)});
    chain.push_back(PayloadSpec{kPayloadTsr, false, buildTsBody(ts)});
  }

  IkeMessageSpec spec;
  spec.initiator_spi = spi;
  spec.responder_spi = 0;
  spec.exchange_type = kExchangeIkeSaInit;
  spec.flags = 0x08U;
  spec.message_id = 0;
  spec.payloads = chain;
  spec.prepend_non_esp_marker = marker;
  return buildIkeMessage(spec);
}

void mutate(Xorshift64& rng, std::vector<std::uint8_t>& buffer) {
  if (buffer.empty()) {
    return;
  }
  const unsigned int operations = 1U + rng.below(4U);
  for (unsigned int operation = 0; operation < operations; ++operation) {
    if (buffer.empty()) {
      break;
    }
    switch (rng.below(5U)) {
      case 0: { // flip a byte
        const std::size_t index = static_cast<std::size_t>(
            rng.below(static_cast<std::uint32_t>(buffer.size())));
        buffer[index] = static_cast<std::uint8_t>(buffer[index] ^ rng.byte());
        break;
      }
      case 1: { // overwrite a byte
        const std::size_t index = static_cast<std::size_t>(
            rng.below(static_cast<std::uint32_t>(buffer.size())));
        buffer[index] = rng.byte();
        break;
      }
      case 2: { // truncate
        const std::size_t new_size = static_cast<std::size_t>(
            rng.below(static_cast<std::uint32_t>(buffer.size() + 1U)));
        buffer.resize(new_size);
        break;
      }
      case 3: { // insert bytes
        const std::size_t index = static_cast<std::size_t>(
            rng.below(static_cast<std::uint32_t>(buffer.size() + 1U)));
        const std::size_t count = static_cast<std::size_t>(rng.below(16U));
        buffer.insert(buffer.begin() + static_cast<std::ptrdiff_t>(index),
                      count, rng.byte());
        break;
      }
      default: { // append bytes
        const std::size_t count = static_cast<std::size_t>(rng.below(32U));
        for (std::size_t i = 0; i < count; ++i) {
          buffer.push_back(rng.byte());
        }
        break;
      }
    }
  }
}

} // namespace

int main(int argc, char** argv) {
  std::uint64_t iterations = 200000U;
  std::uint64_t seed = 0x123456789abcdef0ULL;
  if (argc > 1) {
    iterations = static_cast<std::uint64_t>(std::strtoull(argv[1], nullptr, 10));
  }
  if (argc > 2) {
    seed = static_cast<std::uint64_t>(std::strtoull(argv[2], nullptr, 10));
  }

  Xorshift64 rng(seed);
  std::array<std::uint8_t, 32> secret{};
  for (std::size_t i = 0; i < secret.size(); ++i) {
    secret[i] = static_cast<std::uint8_t>(i);
  }
  const CookieAuthority authority(secret);
  GuardConfig config;
  config.cookie_authority = authority;

  std::uint64_t accepted = 0;
  for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
    std::vector<std::uint8_t> datagram;
    if (rng.below(2U) == 0U) {
      datagram = randomBuffer(rng, 512);
    } else {
      datagram = validTemplate(rng, authority);
      mutate(rng, datagram);
    }

    FlowEndpoint flow;
    flow.source_ip = IpAddress::ipv4(rng.byte(), rng.byte(), rng.byte(),
                                     rng.byte());
    flow.source_port = static_cast<std::uint16_t>(rng.next() & 0xffffU);
    flow.destination_port = (rng.below(2U) == 0U) ? 500U : 4500U;
    config.cookie_protection = (rng.below(2U) == 0U);

    const GuardVerdict verdict =
        inspectUdpDatagram(datagram.data(), datagram.size(), flow, config,
                           nullptr);
    if (verdict.accepted()) {
      ++accepted;
    }

    // Direct structural parser entry as well, on the same bytes.
    (void)detail::parseIkeMessage(datagram.data(), datagram.size());
  }

  std::printf("fuzz done: %llu iterations, %llu accepted, seed=%llu\n",
              static_cast<unsigned long long>(iterations),
              static_cast<unsigned long long>(accepted),
              static_cast<unsigned long long>(seed));
  return 0;
}
