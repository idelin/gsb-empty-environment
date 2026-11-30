// SPDX-License-Identifier: MIT
//
// Multi-level CXL 3.0 topology model:
//
//   CFMWS root window  (HPA interleaved across host bridges)
//     -> Host Bridge HDM decoders   (interleave across down-links)
//       -> CXL Switch HDM decoders  (target list of down-links / cascade)
//         -> Endpoint HDM decoders  (DPA offset accumulation)
//
// Every level performs the same fold: the offset inside the decoder window is
// split by (IG, IW) into (target slot, slice offset).  The slice offset is the
// address space seen by the selected child, so a cascade of decoders is a
// composition of bijections and the whole HPA -> DPA path is exactly
// invertible.
//
// DPA_SKIP is meaningful on the decoder that produces the device physical
// address, i.e. the endpoint decoder.  Multiple endpoint decoders that map
// different local windows onto one device must use contiguous, non-overlapping
// DPA ranges (validated by validate_dpa_chains()).
#ifndef CXL_ENGINE_HPP
#define CXL_ENGINE_HPP

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "cxl/decoder.hpp"
#include "cxl/interleave.hpp"
#include "cxl/types.hpp"

namespace cxl {

enum class NodeKind : u8 {
  HostBridge,
  Switch,
  Endpoint,
};

const char* to_string(NodeKind k) noexcept;

// CXL Fixed Memory Window Structure: the root HPA window.
struct Cfwm {
  u32 id = 0;
  std::string name;
  u64 base = 0;
  u64 size = 0;
  u32 ig = 256;
  u32 iw = 1;
  std::vector<u32> targets;  // host bridge node ids, length == iw
};

struct Node {
  u32 id = 0;
  NodeKind kind = NodeKind::Endpoint;
  std::string name;
  u64 dpa_bytes = 0;  // endpoint only: usable DPA capacity
  bool present = true;
  DecoderSet decoders{1};
};

// One routing decision taken while translating an address.
struct Hop {
  bool via_cfwm = false;  // true when this hop is the CFMWS root split
  u32 owner = 0;          // CFMWS id, or node id of the decoder's owner
  u32 decoder = 0;        // decoder index inside the owner
  u32 slot = 0;           // selected target slot
};

struct Translation {
  u32 device = 0;  // endpoint node id
  u64 dpa = 0;
  std::vector<Hop> path;
};

struct ReverseTranslation {
  u64 hpa = 0;
  std::vector<Hop> path;
};

class Engine {
 public:
  // Topology construction -------------------------------------------------
  u32 add_cfwm(std::string name, u64 base, u64 size, u32 ig, u32 iw, std::vector<u32> targets);
  u32 add_node(NodeKind kind, std::string name, u32 decoder_count, u64 dpa_bytes = 0);

  const std::vector<Cfwm>& cfwms() const noexcept { return cfwms_; }
  const std::vector<Node>& nodes() const noexcept { return nodes_; }
  const Node* find_node(u32 id) const noexcept;
  Node* find_node(u32 id) noexcept;

  // Decoder programming ---------------------------------------------------
  Status program(u32 node, u32 index, const DecoderConfig& cfg);
  Status commit(u32 node, u32 index);
  Status commit_all(u32 node);
  Status uncommit_all(u32 node);
  void inject_commit_failure(u32 node, u32 index);

  // Translation -----------------------------------------------------------
  Result<Translation> translate(u64 hpa) const;
  Result<ReverseTranslation> reverse(u32 device, u64 dpa) const;

  // Validation ------------------------------------------------------------
  Status validate() const;
  Status validate_dpa_chains() const;

  // Hot plug --------------------------------------------------------------
  Status hot_remove(u32 device);
  Status restore(u32 device);

 private:
  struct Link {
    bool via_cfwm = false;
    u32 parent = 0;   // CFMWS id or node id
    u32 decoder = 0;  // decoder index (unused for CFMWS)
    u32 slot = 0;
  };

  Result<Translation> walk_down(u32 node_id, u64 addr, std::vector<Hop>& path, u32 depth) const;
  bool subtree_contains(u32 root, u32 target) const;
  void collect_parent_links(std::vector<std::vector<Link>>& links) const;
  bool ascent(u32 node_id, u64 addr, const std::vector<std::vector<Link>>& links,
              std::vector<Hop>& path, u64& hpa_out, u32 depth) const;

  std::vector<Cfwm> cfwms_;
  std::vector<Node> nodes_;
};

// ---------------------------------------------------------------------------
// Inline implementation
// ---------------------------------------------------------------------------

inline const char* to_string(NodeKind k) noexcept {
  switch (k) {
    case NodeKind::HostBridge: return "HostBridge";
    case NodeKind::Switch: return "Switch";
    case NodeKind::Endpoint: return "Endpoint";
  }
  return "Unknown";
}

inline u32 Engine::add_cfwm(std::string name, u64 base, u64 size, u32 ig, u32 iw, std::vector<u32> targets) {
  Cfwm w;
  w.id = static_cast<u32>(cfwms_.size());
  w.name = std::move(name);
  w.base = base;
  w.size = size;
  w.ig = ig;
  w.iw = iw;
  w.targets = std::move(targets);
  cfwms_.push_back(std::move(w));
  return static_cast<u32>(cfwms_.size() - 1);
}

inline u32 Engine::add_node(NodeKind kind, std::string name, u32 decoder_count, u64 dpa_bytes) {
  Node n;
  n.id = static_cast<u32>(nodes_.size());
  n.kind = kind;
  n.name = std::move(name);
  n.dpa_bytes = dpa_bytes;
  n.decoders = DecoderSet(decoder_count == 0 ? 1u : decoder_count);
  nodes_.push_back(std::move(n));
  return static_cast<u32>(nodes_.size() - 1);
}

inline const Node* Engine::find_node(u32 id) const noexcept {
  return id < nodes_.size() ? &nodes_[static_cast<std::size_t>(id)] : nullptr;
}

inline Node* Engine::find_node(u32 id) noexcept {
  return id < nodes_.size() ? &nodes_[static_cast<std::size_t>(id)] : nullptr;
}

inline Status Engine::program(u32 node, u32 index, const DecoderConfig& cfg) {
  Node* n = find_node(node);
  if (n == nullptr) {
    return Status::fail(Errc::NotFound, "node does not exist");
  }
  DecoderConfig c = cfg;
  if (n->kind == NodeKind::Endpoint) {
    if (c.iw != 1u) {
      return Status::fail(Errc::InvalidTopology, "endpoint decoders must be single-target");
    }
    if (c.targets.empty()) {
      c.targets.push_back(node);
    } else if (c.targets.size() != 1u || c.targets[0] != node) {
      return Status::fail(Errc::InvalidTarget, "endpoint decoder target must be the endpoint itself");
    }
  } else {
    if (c.dpa_skip != 0) {
      return Status::fail(Errc::InvalidTopology, "intermediate decoder DPA_SKIP must be zero");
    }
    for (u32 t : c.targets) {
      const Node* child = find_node(t);
      if (child == nullptr) {
        return Status::fail(Errc::InvalidTarget, "decoder target node does not exist");
      }
      if (t == node) {
        return Status::fail(Errc::InvalidTarget, "decoder cannot target itself");
      }
    }
  }
  return n->decoders.program(index, c);
}

inline Status Engine::commit(u32 node, u32 index) {
  Node* n = find_node(node);
  if (n == nullptr) {
    return Status::fail(Errc::NotFound, "node does not exist");
  }
  return n->decoders.commit(index);
}

inline Status Engine::commit_all(u32 node) {
  Node* n = find_node(node);
  if (n == nullptr) {
    return Status::fail(Errc::NotFound, "node does not exist");
  }
  return n->decoders.commit_all();
}

inline Status Engine::uncommit_all(u32 node) {
  Node* n = find_node(node);
  if (n == nullptr) {
    return Status::fail(Errc::NotFound, "node does not exist");
  }
  return n->decoders.uncommit_all();
}

inline void Engine::inject_commit_failure(u32 node, u32 index) {
  Node* n = find_node(node);
  if (n != nullptr && n->decoders.index_ok(index)) {
    n->decoders.at(index).inject_commit_failure();
  }
}

inline Result<Translation> Engine::walk_down(u32 node_id, u64 addr, std::vector<Hop>& path,
                                             u32 depth) const {
  if (depth > nodes_.size()) {
    return Result<Translation>::failure(Errc::InvalidTopology);  // cycle guard
  }
  const Node* n = find_node(node_id);
  if (n == nullptr) {
    return Result<Translation>::failure(Errc::NotFound);
  }
  if (!n->present) {
    return Result<Translation>::failure(Errc::DeviceAbsent);
  }

  for (u32 i = 0; i < n->decoders.count(); ++i) {
    const HdmDecoder& d = n->decoders.at(i);
    if (!d.committed() || !d.contains(addr)) {
      continue;
    }
    const DecoderConfig& c = d.config();
    const u64 off = addr - c.base;
    const Split s = split_offset(off, c.ig, c.iw);
    path.push_back(Hop{false, n->id, i, s.slot});

    if (n->kind == NodeKind::Endpoint) {
      Translation tr;
      tr.device = n->id;
      tr.dpa = c.dpa_skip + s.offset;
      tr.path = path;
      return Result<Translation>::success(std::move(tr));
    }
    if (s.slot >= c.targets.size()) {
      return Result<Translation>::failure(Errc::InvalidTopology);
    }
    return walk_down(c.targets[static_cast<std::size_t>(s.slot)], s.offset, path, depth + 1);
  }
  return Result<Translation>::failure(Errc::NoDecoder);
}

inline Result<Translation> Engine::translate(u64 hpa) const {
  for (const Cfwm& w : cfwms_) {
    if (hpa < w.base || hpa >= w.base + w.size) {
      continue;
    }
    if (w.iw == 0u || w.targets.size() != static_cast<std::size_t>(w.iw)) {
      return Result<Translation>::failure(Errc::InvalidTopology);
    }
    const u64 off = hpa - w.base;
    const Split s = split_offset(off, w.ig, w.iw);
    if (s.slot >= w.targets.size()) {
      return Result<Translation>::failure(Errc::InvalidTopology);
    }
    std::vector<Hop> path;
    path.push_back(Hop{true, w.id, 0u, s.slot});
    return walk_down(w.targets[static_cast<std::size_t>(s.slot)], s.offset, path, 0);
  }
  return Result<Translation>::failure(Errc::NotFound);
}

inline void Engine::collect_parent_links(std::vector<std::vector<Link>>& links) const {
  links.assign(nodes_.size(), {});
  for (const Cfwm& w : cfwms_) {
    for (u32 slot = 0; slot < w.targets.size(); ++slot) {
      const u32 child = w.targets[static_cast<std::size_t>(slot)];
      if (child < nodes_.size()) {
        links[static_cast<std::size_t>(child)].push_back(Link{true, w.id, 0u, slot});
      }
    }
  }
  for (const Node& n : nodes_) {
    if (n.kind == NodeKind::Endpoint) {
      continue;
    }
    for (u32 i = 0; i < n.decoders.count(); ++i) {
      const HdmDecoder& d = n.decoders.at(i);
      if (!d.committed()) {
        continue;
      }
      const DecoderConfig& c = d.config();
      for (u32 slot = 0; slot < c.targets.size(); ++slot) {
        const u32 child = c.targets[static_cast<std::size_t>(slot)];
        if (child < nodes_.size()) {
          links[static_cast<std::size_t>(child)].push_back(Link{false, n.id, i, slot});
        }
      }
    }
  }
}

inline bool Engine::ascent(u32 node_id, u64 addr, const std::vector<std::vector<Link>>& links,
                           std::vector<Hop>& path, u64& hpa_out, u32 depth) const {
  if (depth > nodes_.size()) {
    return false;  // cycle guard
  }
  if (node_id >= links.size()) {
    return false;
  }
  for (const Link& l : links[static_cast<std::size_t>(node_id)]) {
    if (l.via_cfwm) {
      const Cfwm& w = cfwms_[static_cast<std::size_t>(l.parent)];
      const u32 gw = ctz(static_cast<u64>(w.ig));
      const u64 packed = addr >> gw;
      const u64 within = addr & (static_cast<u64>(w.ig) - 1ull);
      const u64 x = unfold_granule(packed, l.slot, w.iw);
      hpa_out = w.base + (x << gw) + within;
      path.push_back(Hop{true, w.id, 0u, l.slot});
      return true;
    }
    const Node* p = find_node(l.parent);
    if (p == nullptr) {
      continue;
    }
    const HdmDecoder& d = p->decoders.at(l.decoder);
    if (!d.committed()) {
      continue;
    }
    const DecoderConfig& c = d.config();
    const u32 gw = ctz(static_cast<u64>(c.ig));
    const u64 packed = addr >> gw;
    const u64 within = addr & (static_cast<u64>(c.ig) - 1ull);
    const u64 x = unfold_granule(packed, l.slot, c.iw);
    const u64 parent_addr = c.base + (x << gw) + within;
    path.push_back(Hop{false, p->id, l.decoder, l.slot});
    if (ascent(p->id, parent_addr, links, path, hpa_out, depth + 1)) {
      return true;
    }
    path.pop_back();
  }
  return false;
}

inline Result<ReverseTranslation> Engine::reverse(u32 device, u64 dpa) const {
  const Node* n = find_node(device);
  if (n == nullptr || n->kind != NodeKind::Endpoint) {
    return Result<ReverseTranslation>::failure(Errc::NotFound);
  }
  if (!n->present) {
    return Result<ReverseTranslation>::failure(Errc::DeviceAbsent);
  }

  for (u32 i = 0; i < n->decoders.count(); ++i) {
    const HdmDecoder& d = n->decoders.at(i);
    if (!d.committed()) {
      continue;
    }
    const DecoderConfig& c = d.config();
    if (dpa < c.dpa_skip || dpa >= c.dpa_skip + c.size) {
      continue;
    }
    // Undo the endpoint skip to recover the endpoint-local address.
    const u64 local = c.base + (dpa - c.dpa_skip);

    std::vector<std::vector<Link>> links;
    collect_parent_links(links);
    std::vector<Hop> path;
    path.push_back(Hop{false, n->id, i, 0u});
    u64 hpa = 0;
    if (!ascent(n->id, local, links, path, hpa, 0)) {
      return Result<ReverseTranslation>::failure(Errc::NoDecoder);
    }
    // Verify: the reconstructed HPA must translate back to the same (device, dpa).
    Result<Translation> check = translate(hpa);
    if (!check.ok()) {
      return Result<ReverseTranslation>::failure(check.code == Errc::NotFound ? Errc::OutOfWindow : check.code);
    }
    if (check.value.device != device || check.value.dpa != dpa) {
      return Result<ReverseTranslation>::failure(Errc::InvalidTopology);
    }
    ReverseTranslation out;
    out.hpa = hpa;
    out.path.assign(path.rbegin(), path.rend());
    return Result<ReverseTranslation>::success(std::move(out));
  }
  return Result<ReverseTranslation>::failure(Errc::NotFound);
}

inline bool Engine::subtree_contains(u32 root, u32 target) const {
  if (root == target) {
    return true;
  }
  const Node* n = find_node(root);
  if (n == nullptr) {
    return false;
  }
  if (n->kind == NodeKind::Endpoint) {
    return false;  // endpoints are leaves; their decoder targets themselves
  }
  for (u32 i = 0; i < n->decoders.count(); ++i) {
    const HdmDecoder& d = n->decoders.at(i);
    if (!d.committed()) {
      continue;
    }
    for (u32 t : d.config().targets) {
      if (subtree_contains(t, target)) {
        return true;
      }
    }
  }
  return false;
}

inline Status Engine::validate_dpa_chains() const {
  for (const Node& n : nodes_) {
    if (n.kind != NodeKind::Endpoint) {
      continue;
    }
    std::vector<const HdmDecoder*> active;
    for (u32 i = 0; i < n.decoders.count(); ++i) {
      if (n.decoders.at(i).committed()) {
        active.push_back(&n.decoders.at(i));
      }
    }
    std::sort(active.begin(), active.end(), [](const HdmDecoder* a, const HdmDecoder* b) {
      return a->config().dpa_skip < b->config().dpa_skip;
    });
    u64 expect = 0;
    for (const HdmDecoder* d : active) {
      if (d->config().dpa_skip != expect) {
        return Status::fail(Errc::DpaSkipViolation, "DPA skip is not contiguous on device " + n.name);
      }
      expect = d->config().dpa_skip + d->config().size;
    }
    if (n.dpa_bytes != 0 && expect > n.dpa_bytes) {
      return Status::fail(Errc::DpaSkipViolation, "DPA range exceeds device capacity on " + n.name);
    }
  }
  return Status::success();
}

inline Status Engine::validate() const {
  // CFMWS static constraints and non-overlap.
  for (std::size_t i = 0; i < cfwms_.size(); ++i) {
    const Cfwm& w = cfwms_[i];
    if (!valid_granularity(w.ig) || !valid_ways(w.iw)) {
      return Status::fail(Errc::InvalidTopology, "CFMWS has invalid IG/IW");
    }
    if (!is_aligned(w.base, kDecoderAlign) || w.size == 0 || !is_aligned(w.size, kDecoderAlign)) {
      return Status::fail(Errc::InvalidTopology, "CFMWS base/size must be 256 MiB aligned");
    }
    if (w.targets.size() != static_cast<std::size_t>(w.iw)) {
      return Status::fail(Errc::InvalidTopology, "CFMWS target count != IW");
    }
    for (u32 t : w.targets) {
      const Node* n = find_node(t);
      if (n == nullptr || n->kind == NodeKind::Endpoint) {
        return Status::fail(Errc::InvalidTopology, "CFMWS target must be a host bridge");
      }
    }
    for (std::size_t j = i + 1; j < cfwms_.size(); ++j) {
      const Cfwm& o = cfwms_[j];
      if (w.base < o.base + o.size && o.base < w.base + w.size) {
        return Status::fail(Errc::Overlap, "CFMWS root windows overlap");
      }
    }
  }

  // Per-node decoder sanity and capacity nesting.
  for (const Node& n : nodes_) {
    for (u32 i = 0; i < n.decoders.count(); ++i) {
      const HdmDecoder& d = n.decoders.at(i);
      if (!d.committed()) {
        continue;
      }
      const DecoderConfig& c = d.config();
      if (c.targets.size() != static_cast<std::size_t>(c.iw)) {
        return Status::fail(Errc::InvalidTopology, "committed decoder target count != IW");
      }
      if (n.kind != NodeKind::Endpoint) {
        if (c.dpa_skip != 0) {
          return Status::fail(Errc::InvalidTopology, "intermediate DPA_SKIP must be zero");
        }
        const u64 cap = slice_capacity(c.size, c.ig, c.iw);
        for (u32 t : c.targets) {
          const Node* child = find_node(t);
          if (child == nullptr) {
            return Status::fail(Errc::InvalidTopology, "decoder target missing");
          }
          for (u32 j = 0; j < child->decoders.count(); ++j) {
            const HdmDecoder& cd = child->decoders.at(j);
            if (cd.committed() && cd.end() > cap) {
              return Status::fail(Errc::InvalidTopology, "child decoder window exceeds parent slice");
            }
          }
        }
      } else if (n.dpa_bytes != 0 && c.dpa_skip + c.size > n.dpa_bytes) {
        return Status::fail(Errc::InvalidTopology, "endpoint decoder exceeds device capacity");
      }
    }
  }

  // Cycle detection: every node must be reachable from a CFMWS root and the
  // graph must be acyclic.
  std::vector<u8> colour(nodes_.size(), 0);  // 0 = white, 1 = grey, 2 = black
  struct Dfs {
    const Engine* e;
    std::vector<u8>* colour;
    bool cycle = false;
    void visit(u32 id) {
      if (cycle || id >= colour->size()) {
        return;
      }
      u8& c = (*colour)[static_cast<std::size_t>(id)];
      if (c == 1) {
        cycle = true;
        return;
      }
      if (c == 2) {
        return;
      }
      c = 1;
      const Node* n = e->find_node(id);
      if (n != nullptr && n->kind != NodeKind::Endpoint) {
        for (u32 i = 0; i < n->decoders.count(); ++i) {
          const HdmDecoder& d = n->decoders.at(i);
          if (!d.committed()) {
            continue;
          }
          for (u32 t : d.config().targets) {
            visit(t);
          }
        }
      }
      c = 2;
    }
  };
  Dfs dfs{this, &colour, false};
  for (const Cfwm& w : cfwms_) {
    for (u32 t : w.targets) {
      dfs.visit(t);
    }
  }
  if (dfs.cycle) {
    return Status::fail(Errc::InvalidTopology, "topology contains a cycle");
  }

  return validate_dpa_chains();
}

inline Status Engine::hot_remove(u32 device) {
  Node* n = find_node(device);
  if (n == nullptr || n->kind != NodeKind::Endpoint) {
    return Status::fail(Errc::NotFound, "endpoint does not exist");
  }
  if (!n->present) {
    return Status::fail(Errc::DeviceAbsent, "endpoint already removed");
  }
  // Uncommit, in reverse index order, the decoders of every node that can
  // route to this device.
  for (Node& p : nodes_) {
    if (p.kind == NodeKind::Endpoint) {
      continue;
    }
    bool hit = false;
    for (u32 i = 0; i < p.decoders.count(); ++i) {
      const HdmDecoder& d = p.decoders.at(i);
      if (!d.committed()) {
        continue;
      }
      for (u32 t : d.config().targets) {
        if (subtree_contains(t, device)) {
          hit = true;
          break;
        }
      }
      if (hit) {
        break;
      }
    }
    if (!hit) {
      continue;
    }
    // Dropping a whole node keeps every downstream decoder consistent: a
    // partially removed target list would leave higher decoders uncommittable.
    for (std::size_t i = p.decoders.count(); i > 0; --i) {
      const u32 idx = static_cast<u32>(i - 1);
      if (!p.decoders.at(idx).committed()) {
        continue;
      }
      Status st = p.decoders.uncommit(idx);
      if (!st.ok()) {
        return st;
      }
    }
  }
  // The endpoint's own decoders lose their backing store.
  Status st = n->decoders.uncommit_all();
  if (!st.ok()) {
    return st;
  }
  n->present = false;
  return Status::success();
}

inline Status Engine::restore(u32 device) {
  Node* n = find_node(device);
  if (n == nullptr || n->kind != NodeKind::Endpoint) {
    return Status::fail(Errc::NotFound, "endpoint does not exist");
  }
  n->present = true;
  return Status::success();
}

}  // namespace cxl

#endif  // CXL_ENGINE_HPP
