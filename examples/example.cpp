// SPDX-License-Identifier: MIT
//
// Minimal example: a CFMWS window interleaved 3 ways across a host bridge and
// two switch branches, showing HPA -> (device, DPA) and the reverse mapping.
#include <iomanip>
#include <iostream>

#include "cxl/cxl.hpp"

namespace {

constexpr cxl::u64 kGiB = 1024ull * 1024ull * 1024ull;

cxl::DecoderConfig cfg(cxl::u64 base, cxl::u64 size, cxl::u32 ig, cxl::u32 iw,
                       std::vector<cxl::u32> targets) {
  cxl::DecoderConfig c;
  c.base = base;
  c.size = size;
  c.ig = ig;
  c.iw = iw;
  c.targets = std::move(targets);
  return c;
}

}  // namespace

int main() {
  cxl::Engine e;

  const cxl::u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb0", 1);
  const cxl::u32 sw = e.add_node(cxl::NodeKind::Switch, "sw0", 1);
  std::vector<cxl::u32> eps;
  for (int i = 0; i < 3; ++i) {
    const cxl::u32 ep = e.add_node(cxl::NodeKind::Endpoint, "ep" + std::to_string(i), 1, 4ull * kGiB);
    if (!e.program(ep, 0, cfg(0, 4ull * kGiB, 1024, 1, {ep})).ok()) {
      return 1;
    }
    if (!e.commit_all(ep).ok()) {
      return 1;
    }
    eps.push_back(ep);
  }
  if (!e.program(sw, 0, cfg(0, 12ull * kGiB, 512, 3, eps)).ok() || !e.commit_all(sw).ok()) {
    return 1;
  }
  if (!e.program(hb, 0, cfg(0, 12ull * kGiB, 4096, 1, {sw})).ok() || !e.commit_all(hb).ok()) {
    return 1;
  }
  const cxl::u32 cfwm = e.add_cfwm("cfmws0", 0x1000ull * 0x1000000000ull, 12ull * kGiB, 2048, 1, {hb});
  (void)cfwm;

  const cxl::Status v = e.validate();
  if (!v.ok()) {
    std::cout << "topology invalid: " << cxl::to_string(v.code) << " " << v.detail << "\n";
    return 1;
  }

  std::cout << "CXL HDM decoder example (library " << cxl::library_version() << ")\n";
  std::cout << "24 consecutive 256B granules at the start of the window:\n";
  std::cout << "   HPA                 -> device   DPA                 route\n";

  const cxl::u64 root_base = e.cfwms()[0].base;
  for (cxl::u64 g = 0; g < 24; ++g) {
    const cxl::u64 hpa = root_base + g * 256ull;
    const cxl::Result<cxl::Translation> tr = e.translate(hpa);
    if (!tr.ok()) {
      std::cout << "   no route\n";
      continue;
    }
    std::cout << "   0x" << std::hex << std::setw(12) << std::setfill('0') << hpa << std::dec
              << "  -> ep" << tr.value.device << "     0x" << std::hex << std::setw(12)
              << std::setfill('0') << tr.value.dpa << std::dec << "   ";
    for (const cxl::Hop& h : tr.value.path) {
      std::cout << "[" << (h.via_cfwm ? "cfwm" : cxl::to_string(e.find_node(h.owner)->kind)) << ":"
                << h.slot << "]";
    }
    std::cout << "\n";
  }

  std::cout << "\nReverse mapping of the first 12 DPA bytes of each endpoint:\n";
  for (cxl::u32 ep : eps) {
    const cxl::Result<cxl::ReverseTranslation> rv = e.reverse(ep, 0);
    if (rv.ok()) {
      std::cout << "   ep" << ep << " dpa 0x0 -> hpa 0x" << std::hex << rv.value.hpa << std::dec
                << "\n";
    }
  }
  return 0;
}
