#include "whart/analyzer.hpp"

#include <cstdint>
#include <string>
#include <utility>

namespace whart {

GatewayAnalyzer::GatewayAnalyzer(Aes128Block aes, GatewayConfig config)
    : aes_(std::move(aes)), config_(config) {}

void GatewayAnalyzer::set_network_key(const Key& key) {
  network_key_ = key;
}

void GatewayAnalyzer::allow_network_id(std::uint16_t network_id) {
  allowed_network_ids_.insert(network_id);
}

bool GatewayAnalyzer::network_allowed(std::uint16_t network_id) const {
  return allowed_network_ids_.count(network_id) != 0;
}

bool GatewayAnalyzer::register_node(const NodeRegistration& registration) {
  if (nodes_.count(registration.eui64) != 0) {
    return false;
  }
  if (registration.nickname.has_value() &&
      nickname_index_.count(*registration.nickname) != 0) {
    return false;
  }

  auto node = std::make_unique<Node>();
  node->eui = registration.eui64;
  node->nickname = registration.nickname;
  node->join_key = registration.join_key;
  node->session_key = registration.session_key;
  node->joined = registration.joined;
  node->high_water = registration.initial_high_water & kAsnMask;

  nodes_.emplace(registration.eui64, std::move(node));
  if (registration.nickname.has_value()) {
    nickname_index_.emplace(*registration.nickname, registration.eui64);
  }
  return true;
}

bool GatewayAnalyzer::complete_join(const Address& node,
                                    const Key& session_key) {
  Node* record = find_node(node);
  if (record == nullptr) {
    return false;
  }
  record->session_key = session_key;
  record->joined = true;
  return true;
}

std::optional<std::uint64_t> GatewayAnalyzer::asn_high_water(
    const Address& node) const {
  const Node* record = find_node(node);
  if (record == nullptr) {
    return std::nullopt;
  }
  return record->high_water;
}

bool GatewayAnalyzer::is_joined(const Address& node) const {
  const Node* record = find_node(node);
  return record != nullptr && record->joined;
}

AnalysisResult GatewayAnalyzer::analyze(ByteView raw) {
  AnalysisResult result;
  DlpduFrame dl;

  result.status = parse_dlpdu(raw, dl);
  if (result.status != Status::Ok) {
    result.detail = "DLPDU framing is truncated or invalid";
    return result;
  }
  result.asn = dl.asn;

  if (!network_allowed(dl.network_id)) {
    result.status = Status::NetworkIdRejected;
    result.detail = "frame carries a Network ID outside the allow-list";
    result.dlpdu = dl;
    return result;
  }

  Node* node = find_node(dl.src);
  if (node == nullptr) {
    result.status = Status::UnknownNode;
    result.detail = "source address is not registered";
    result.dlpdu = dl;
    return result;
  }

  const bool data_frame = dl.type == DlpduType::Data;
  if (!dl.secured &&
      (config_.require_secured_dlpdu ||
       (data_frame && config_.require_secured_data_dlpdu))) {
    result.status = Status::InsecureDlpdu;
    result.detail = "plaintext DLPDU rejected by policy";
    result.dlpdu = dl;
    return result;
  }

  if (dl.secured) {
    if (dl.key_type == KeyType::Reserved) {
      result.status = Status::UnsupportedKeyType;
      result.detail = "reserved DLPDU key type";
      result.dlpdu = dl;
      return result;
    }
    if (node->joined && dl.key_type == KeyType::Join) {
      result.status = Status::JoinKeyDowngrade;
      result.detail = "joined node attempted a Join-key DLPDU";
      result.dlpdu = dl;
      return result;
    }
    if (!node->joined && dl.key_type == KeyType::Session) {
      result.status = Status::JoinRequired;
      result.detail = "Session-key DLPDU seen before join completion";
      result.dlpdu = dl;
      return result;
    }

    const Key* key = select_key(*node, dl.key_type);
    if (key == nullptr) {
      result.status = Status::MissingKey;
      result.detail = "selected DLPDU key is not provisioned";
      result.dlpdu = dl;
      return result;
    }

    result.status = check_asn(*node, dl.asn);
    if (result.status != Status::Ok) {
      result.detail =
          result.status == Status::Replay
              ? "ASN was already observed for this node"
              : "ASN is older than the node replay window";
      result.dlpdu = dl;
      return result;
    }

    const Nonce nonce =
        build_nonce(domain_for_key_type(dl.key_type), dl.asn, dl.network_id,
                    dl.dst, dl.src);
    std::vector<std::uint8_t> plaintext;
    if (!ccm_star_decrypt(aes_, *key, nonce, view(dlpdu_aad(dl)),
                          view(dl.payload), dl.mic.data(), dl.mic.size(),
                          plaintext)) {
      result.status = Status::LinkMicFailure;
      result.detail = "DLPDU AES-CCM* MIC verification failed";
      result.dlpdu = dl;
      return result;
    }
    dl.payload = std::move(plaintext);
  } else {
    result.status = check_asn(*node, dl.asn);
    if (result.status != Status::Ok) {
      result.detail =
          result.status == Status::Replay
              ? "ASN was already observed for this node"
              : "ASN is older than the node replay window";
      result.dlpdu = dl;
      return result;
    }
  }

  result.dlpdu = dl;

  if (dl.type != DlpduType::Data) {
    result.application_payload = dl.payload;
    commit_asn(*node, dl.asn);
    result.status = Status::Ok;
    result.detail.clear();
    return result;
  }

  NpduFrame np;
  result.status = parse_npdu(view(dl.payload), np);
  if (result.status != Status::Ok) {
    result.detail = "embedded NPDU framing is truncated or invalid";
    return result;
  }

  if (!np.secured && config_.require_secured_npdu) {
    result.status = Status::InsecureNpdu;
    result.detail = "plaintext NPDU rejected for a Data frame";
    result.npdu = np;
    return result;
  }

  if (np.asn_lsb != static_cast<std::uint16_t>(dl.asn & 0xFFFFU)) {
    result.status = Status::AsnLsbMismatch;
    result.detail = "NPDU ASN LSB does not match the outer DLPDU ASN";
    result.npdu = np;
    return result;
  }

  if (np.ttl == 0) {
    result.status = Status::TtlExpired;
    result.detail = "NPDU TTL is zero";
    result.npdu = np;
    return result;
  }

  if (route_has_loop(np)) {
    result.status = Status::RoutingLoop;
    result.detail = "source route contains a repeated hop";
    result.npdu = np;
    return result;
  }

  if (np.secured) {
    if (np.key_type == KeyType::Reserved) {
      result.status = Status::UnsupportedKeyType;
      result.detail = "reserved NPDU key type";
      result.npdu = np;
      return result;
    }
    if (node->joined && np.key_type == KeyType::Join) {
      result.status = Status::JoinKeyDowngrade;
      result.detail = "joined node attempted a Join-key NPDU";
      result.npdu = np;
      return result;
    }
    if (!node->joined && np.key_type == KeyType::Session) {
      result.status = Status::JoinRequired;
      result.detail = "Session-key NPDU seen before join completion";
      result.npdu = np;
      return result;
    }

    const Key* key = select_key(*node, np.key_type);
    if (key == nullptr) {
      result.status = Status::MissingKey;
      result.detail = "selected NPDU key is not provisioned";
      result.npdu = np;
      return result;
    }

    const Nonce nonce =
        build_nonce(domain_for_key_type(np.key_type), dl.asn, dl.network_id,
                    np.dst, np.src);
    std::vector<std::uint8_t> plaintext;
    if (!ccm_star_decrypt(aes_, *key, nonce,
                          view(npdu_aad(np, dl.network_id)), view(np.payload),
                          np.mic.data(), np.mic.size(), plaintext)) {
      result.status = Status::NetworkMicFailure;
      result.detail = "NPDU AES-CCM* MIC verification failed";
      result.npdu = np;
      return result;
    }
    np.payload = std::move(plaintext);
  }

  result.npdu = np;
  result.application_payload = np.payload;
  commit_asn(*node, dl.asn);
  result.status = Status::Ok;
  result.detail.clear();
  return result;
}

GatewayAnalyzer::Node* GatewayAnalyzer::find_node(const Address& address) {
  if (address.long_form) {
    auto it = nodes_.find(address.eui);
    return it == nodes_.end() ? nullptr : it->second.get();
  }
  auto nick = nickname_index_.find(address.nickname);
  if (nick == nickname_index_.end()) {
    return nullptr;
  }
  auto it = nodes_.find(nick->second);
  return it == nodes_.end() ? nullptr : it->second.get();
}

const GatewayAnalyzer::Node* GatewayAnalyzer::find_node(
    const Address& address) const {
  if (address.long_form) {
    auto it = nodes_.find(address.eui);
    return it == nodes_.end() ? nullptr : it->second.get();
  }
  auto nick = nickname_index_.find(address.nickname);
  if (nick == nickname_index_.end()) {
    return nullptr;
  }
  auto it = nodes_.find(nick->second);
  return it == nodes_.end() ? nullptr : it->second.get();
}

const Key* GatewayAnalyzer::select_key(const Node& node,
                                       KeyType key_type) const {
  switch (key_type) {
    case KeyType::Join:
      return node.join_key.has_value() ? &*node.join_key : nullptr;
    case KeyType::Network:
      return network_key_.has_value() ? &*network_key_ : nullptr;
    case KeyType::Session:
      return node.session_key.has_value() ? &*node.session_key : nullptr;
    case KeyType::Reserved:
      break;
  }
  return nullptr;
}

Status GatewayAnalyzer::check_asn(const Node& node, std::uint64_t asn) const {
  if (!node.any_seen) {
    return Status::Ok;
  }
  if (asn > node.high_water) {
    return Status::Ok;
  }
  const std::uint64_t age = node.high_water - asn;
  if (age > config_.replay_window) {
    return Status::AsnOutOfWindow;
  }
  if (node.seen.count(asn) != 0) {
    return Status::Replay;
  }
  return Status::Ok;
}

void GatewayAnalyzer::commit_asn(Node& node, std::uint64_t asn) {
  node.any_seen = true;
  node.seen.insert(asn);
  if (asn > node.high_water) {
    node.high_water = asn;
  }

  const std::uint64_t threshold =
      node.high_water > config_.replay_window
          ? node.high_water - config_.replay_window
          : 0;
  while (!node.seen.empty() && *node.seen.begin() < threshold) {
    node.seen.erase(node.seen.begin());
  }
}

}  // namespace whart
