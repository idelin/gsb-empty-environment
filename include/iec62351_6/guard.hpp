#pragma once

#include "iec62351_6/frame.hpp"
#include "iec62351_6/types.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace iec62351_6 {

class KeyRegistry {
 public:
  void addKey(uint32_t key_id, std::vector<uint8_t> secret);
  bool removeKey(uint32_t key_id);
  bool contains(uint32_t key_id) const;
  const KeyMaterial* findKey(uint32_t key_id) const;
  size_t size() const noexcept;
  void clear();

 private:
  std::map<uint32_t, KeyMaterial> keys_;
};

struct GooseChannelKey {
  uint16_t app_id = 0;
  std::string gocb_ref;

  bool operator<(const GooseChannelKey& other) const {
    if (app_id != other.app_id) return app_id < other.app_id;
    return gocb_ref < other.gocb_ref;
  }
};

struct SvChannelKey {
  uint16_t app_id = 0;
  std::string sv_id;

  bool operator<(const SvChannelKey& other) const {
    if (app_id != other.app_id) return app_id < other.app_id;
    return sv_id < other.sv_id;
  }
};

struct GooseReplayState {
  bool initialized = false;
  uint32_t last_st_num = 0;
  uint32_t last_sq_num = 0;
  uint32_t last_key_id = 0;
  uint64_t last_accepted_time_ms = 0;
};

struct SvReplayState {
  bool initialized = false;
  uint32_t last_smp_cnt = 0;
  uint32_t cycle_modulus = 4000;
  uint32_t wrap_count = 0;
  uint32_t last_conf_rev = 0;
};

class SecureFrameGateway {
 public:
  SecureFrameGateway(SecurityPolicy policy, KeyRegistry keys);

  VerifyResult verify(const std::vector<uint8_t>& frame, uint64_t now_unix_ms);
  VerifyResult verify(const uint8_t* frame, size_t size, uint64_t now_unix_ms);
  VerifyResult verifyParsed(ParseResult parsed, uint64_t now_unix_ms);

  void resetReplayState();
  void setSvCycleModulus(uint16_t app_id, const std::string& sv_id, uint32_t modulus);
  void authorizeSimulationChannel(uint16_t app_id, const std::string& gocb_ref);
  void clearAuthorizedSimulationChannels();

  const SecurityPolicy& policy() const noexcept { return policy_; }
  KeyRegistry& keys() noexcept { return keys_; }
  const KeyRegistry& keys() const noexcept { return keys_; }

  std::map<GooseChannelKey, GooseReplayState> gooseStatesSnapshot() const;
  std::map<SvChannelKey, SvReplayState> svStatesSnapshot() const;

 private:
  SecurityPolicy policy_;
  KeyRegistry keys_;
  mutable std::mutex mutex_;
  std::map<GooseChannelKey, GooseReplayState> goose_states_;
  std::map<SvChannelKey, SvReplayState> sv_states_;
  std::map<SvChannelKey, uint32_t> sv_moduli_;
  std::set<GooseChannelKey> authorized_simulation_channels_;
};

}  // namespace iec62351_6
