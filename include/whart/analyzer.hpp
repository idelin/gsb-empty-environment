#pragma once

#include "whart/frames.hpp"
#include "whart/types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace whart {

struct GatewayConfig {
  /// Oldest ASN accepted below the node's high-water mark.
  std::uint32_t replay_window = 1024;
  /// Reject every plaintext DLPDU, not only Data frames.
  bool require_secured_dlpdu = false;
  /// Data frames are the production-control path and must carry a link MIC.
  bool require_secured_data_dlpdu = true;
  /// Data frames must also carry an authenticated NPDU.
  bool require_secured_npdu = true;
};

struct NodeRegistration {
  std::uint64_t eui64 = 0;
  std::optional<std::uint16_t> nickname;
  std::optional<Key> join_key;
  std::optional<Key> session_key;
  bool joined = false;
  std::uint64_t initial_high_water = 0;
};

struct AnalysisResult {
  Status status = Status::Ok;
  std::string detail;
  std::uint64_t asn = 0;
  DlpduFrame dlpdu;
  NpduFrame npdu;
  std::vector<std::uint8_t> application_payload;

  bool ok() const { return status == Status::Ok; }
};

class GatewayAnalyzer {
 public:
  explicit GatewayAnalyzer(Aes128Block aes, GatewayConfig config = {});

  void set_network_key(const Key& key);
  bool has_network_key() const { return network_key_.has_value(); }

  /// Network IDs are an explicit allow-list.  An empty list rejects every
  /// frame, including broadcast frames from foreign networks.
  void allow_network_id(std::uint16_t network_id);
  bool network_allowed(std::uint16_t network_id) const;

  bool register_node(const NodeRegistration& registration);
  bool complete_join(const Address& node, const Key& session_key);

  std::optional<std::uint64_t> asn_high_water(const Address& node) const;
  bool is_joined(const Address& node) const;

  AnalysisResult analyze(ByteView raw);

 private:
  struct Node {
    std::uint64_t eui = 0;
    std::optional<std::uint16_t> nickname;
    bool joined = false;
    std::optional<Key> join_key;
    std::optional<Key> session_key;
    bool any_seen = false;
    std::uint64_t high_water = 0;
    std::set<std::uint64_t> seen;
  };

  Node* find_node(const Address& address);
  const Node* find_node(const Address& address) const;
  const Key* select_key(const Node& node, KeyType key_type) const;
  Status check_asn(const Node& node, std::uint64_t asn) const;
  void commit_asn(Node& node, std::uint64_t asn);

  Aes128Block aes_;
  GatewayConfig config_;
  std::optional<Key> network_key_;
  std::unordered_set<std::uint16_t> allowed_network_ids_;
  std::unordered_map<std::uint64_t, std::unique_ptr<Node>> nodes_;
  std::unordered_map<std::uint16_t, std::uint64_t> nickname_index_;
};

}  // namespace whart
