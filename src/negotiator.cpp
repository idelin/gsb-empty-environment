#include "ppp_lcp/negotiator.hpp"

#include <algorithm>
#include <array>

namespace ppp_lcp {

LcpNegotiator::LcpNegotiator(LcpNegotiationConfig config)
    : config_(std::move(config)), rng_state_(config_.rng_seed != 0
                                              ? config_.rng_seed
                                              : 0x9E3779B97F4A7C15ULL) {
  offer_magic_ = config_.fixed_magic != 0 ? config_.fixed_magic
                                          : randomUint32();
  offer_authentication_enabled_ = config_.offer_authentication;
}

void LcpNegotiator::setConfig(LcpNegotiationConfig config) {
  config_ = std::move(config);
  if (config_.fixed_magic != 0) {
    offer_magic_ = config_.fixed_magic;
  }
  offer_authentication_enabled_ = config_.offer_authentication;
}

void LcpNegotiator::setMagic(std::uint32_t magic) {
  if (magic != 0) {
    offer_magic_ = magic;
  } else {
    allocateMagic();
  }
}

std::uint32_t LcpNegotiator::randomUint32() {
  std::uint64_t state = rng_state_;
  if (state == 0) {
    state = 0x9E3779B97F4A7C15ULL;
  }
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  rng_state_ = state;
  return static_cast<std::uint32_t>(state ^ (state >> 32));
}

std::uint32_t LcpNegotiator::allocateMagic() {
  std::uint32_t magic = randomUint32();
  if (magic == 0) {
    magic = 1;
  }
  offer_magic_ = magic;
  return magic;
}

std::uint32_t LcpNegotiator::differentMagic(std::uint32_t avoid) {
  std::uint32_t candidate = randomUint32();
  for (int attempt = 0; attempt < 32 && (candidate == 0 || candidate == avoid);
       ++attempt) {
    candidate = randomUint32();
  }
  if (candidate == 0 || candidate == avoid) {
    candidate = static_cast<std::uint32_t>(avoid + 0x9E3779B9U);
    if (candidate == 0) {
      candidate = 1;
    }
  }
  return candidate;
}

LcpOption LcpNegotiator::preferredAuthenticationOption() const {
  return makeAuthenticationOption(config_.preferred_authentication,
                                  config_.authentication_data);
}

std::vector<LcpOption> LcpNegotiator::buildOfferOptions() const {
  std::vector<LcpOption> options;
  if (offer_mru_enabled_) {
    options.push_back(makeMruOption(config_.local_mru));
  }
  if (offer_accm_enabled_) {
    options.push_back(makeAccmOption(config_.local_accm));
  }
  if (offer_magic_enabled_) {
    options.push_back(makeMagicOption(offer_magic_));
  }
  if (offer_authentication_enabled_ && config_.offer_authentication) {
    options.push_back(makeAuthenticationOption(
        config_.authentication_protocol, config_.authentication_data));
  }
  return options;
}

PeerRequestDecision LcpNegotiator::evaluatePeerRequest(
    const LcpPacket& request) {
  PeerRequestDecision decision;
  std::vector<LcpOption> nakOptions;
  std::vector<LcpOption> rejectOptions;
  std::vector<LcpOption> nakOriginalOptions;
  std::array<bool, 256> seenTypes{};

  for (const LcpOption& option : request.options) {
    if (seenTypes[option.type]) {
      rejectOptions.push_back(option);
      continue;
    }
    seenTypes[option.type] = true;

    switch (static_cast<LcpOptionType>(option.type)) {
      case LcpOptionType::MaximumReceiveUnit: {
        std::uint16_t mru = 0;
        if (!optionMruValue(option, mru)) {
          rejectOptions.push_back(option);
          break;
        }
        decision.peer.mru_present = true;
        decision.peer.mru = mru;
        if (mru < config_.minimum_peer_mru) {
          nakOptions.push_back(
              makeMruOption(config_.preferred_peer_mru));
          nakOriginalOptions.push_back(option);
        }
        break;
      }

      case LcpOptionType::AsyncControlCharacterMap: {
        std::uint32_t accm = 0;
        if (!optionAccmValue(option, accm)) {
          rejectOptions.push_back(option);
          break;
        }
        decision.peer.accm_present = true;
        decision.peer.accm = accm;
        break;
      }

      case LcpOptionType::MagicNumber: {
        std::uint32_t magic = 0;
        if (!optionMagicValue(option, magic)) {
          rejectOptions.push_back(option);
          break;
        }
        decision.peer.magic_present = true;
        decision.peer.magic = magic;
        if (config_.loop_guard_enabled && magic == offer_magic_) {
          ++loopback_detections_;
          decision.loopback_suspected = true;
          nakOptions.push_back(
              makeMagicOption(differentMagic(offer_magic_)));
          nakOriginalOptions.push_back(option);
        }
        break;
      }

      case LcpOptionType::AuthenticationProtocol: {
        if (option.value.size() < 2) {
          rejectOptions.push_back(option);
          break;
        }
        const std::uint16_t protocol = readBe16(option.value.data());
        decision.peer.authentication_present = true;
        decision.peer.authentication_protocol = protocol;
        decision.peer.authentication_data.assign(option.value.begin() + 2,
                                                 option.value.end());

        const bool supported =
            std::find(config_.supported_authentication.begin(),
                      config_.supported_authentication.end(), protocol) !=
            config_.supported_authentication.end();
        const bool chapComplete =
            protocol != PPP_PROTOCOL_CHAP || option.value.size() >= 3;

        if (protocol != PPP_PROTOCOL_PAP && protocol != PPP_PROTOCOL_CHAP) {
          rejectOptions.push_back(option);
        } else if (!supported || !chapComplete) {
          nakOptions.push_back(preferredAuthenticationOption());
          nakOriginalOptions.push_back(option);
        }
        break;
      }

      default:
        rejectOptions.push_back(option);
        break;
    }
  }

  decision.peer = decision.peer;

  if (!rejectOptions.empty()) {
    decision.response_code = LcpCode::ConfigureReject;
    decision.response_options = std::move(rejectOptions);
    repeated_nak_count_ = 0;
    last_nak_request_fingerprint_.clear();
    return decision;
  }

  if (!nakOptions.empty()) {
    decision.response_code = LcpCode::ConfigureNak;
    decision.response_options = std::move(nakOptions);

    if (request.data == last_nak_request_fingerprint_) {
      ++repeated_nak_count_;
    } else {
      repeated_nak_count_ = 1;
      last_nak_request_fingerprint_ = request.data;
    }
    decision.repeated_nak_count = repeated_nak_count_;

    if (repeated_nak_count_ > config_.nak_reject_limit) {
      decision.response_code = LcpCode::ConfigureReject;
      decision.response_options = std::move(nakOriginalOptions);
      decision.nak_guard_converted_to_reject = true;
      repeated_nak_count_ = 0;
      last_nak_request_fingerprint_.clear();
    }
    return decision;
  }

  decision.response_code = LcpCode::ConfigureAck;
  decision.response_options = request.options;
  repeated_nak_count_ = 0;
  last_nak_request_fingerprint_.clear();
  return decision;
}

void LcpNegotiator::applyReceivedNak(const LcpPacket& nak) {
  ++received_nak_rounds_;
  for (const LcpOption& option : nak.options) {
    std::uint16_t mru = 0;
    std::uint32_t accm = 0;
    std::uint32_t magic = 0;
    if (optionMruValue(option, mru)) {
      config_.local_mru = mru;
    } else if (optionAccmValue(option, accm)) {
      config_.local_accm = accm;
    } else if (optionMagicValue(option, magic)) {
      setMagic(magic);
    } else if (option.type ==
                   static_cast<std::uint8_t>(
                       LcpOptionType::AuthenticationProtocol) &&
               option.value.size() >= 2) {
      config_.authentication_protocol = readBe16(option.value.data());
      config_.authentication_data.assign(option.value.begin() + 2,
                                          option.value.end());
      offer_authentication_enabled_ = true;
    }
  }
}

bool LcpNegotiator::applyReceivedReject(const LcpPacket& reject) {
  bool requiredAuthenticationRejected = false;
  for (const LcpOption& option : reject.options) {
    switch (static_cast<LcpOptionType>(option.type)) {
      case LcpOptionType::MaximumReceiveUnit:
        offer_mru_enabled_ = false;
        break;
      case LcpOptionType::AsyncControlCharacterMap:
        offer_accm_enabled_ = false;
        break;
      case LcpOptionType::MagicNumber:
        offer_magic_enabled_ = false;
        break;
      case LcpOptionType::AuthenticationProtocol:
        offer_authentication_enabled_ = false;
        if (config_.require_authentication) {
          requiredAuthenticationRejected = true;
        }
        break;
      default:
        break;
    }
  }
  return requiredAuthenticationRejected;
}

void LcpNegotiator::resetGuards() {
  repeated_nak_count_ = 0;
  last_nak_request_fingerprint_.clear();
  loopback_detections_ = 0;
  received_nak_rounds_ = 0;
}

}  // namespace ppp_lcp
