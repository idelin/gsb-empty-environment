// Minimal embedding example: construct a small compliant 4-level EPT image in
// raw 4 KiB pages, audit it with ept_verifier and print the report.
//
// Build via the CMake target `ept_example`, or directly:
//   clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
//     examples/embed_example.cpp src/ept_verifier.cpp -o ept_example

#include "ept_verifier.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>

using namespace eptv;

namespace {

using Page = std::array<std::uint8_t, kTablePageBytes>;
using u64 = std::uint64_t;

void put_entry(Page& page, std::size_t index, u64 raw) {
  for (unsigned byte = 0; byte < 8U; ++byte) {
    page[index * 8U + byte] =
        static_cast<std::uint8_t>((raw >> (8U * byte)) & 0xFFULL);
  }
}

u64 entry(u64 flags, unsigned memory_type, u64 hpa) {
  return flags | (static_cast<u64>(memory_type) << 3) | hpa;
}

}  // namespace

int main() {
  constexpr u64 root_hpa = 0x00100000ULL;
  constexpr u64 pdpt_hpa = 0x00101000ULL;
  constexpr u64 pd_hpa = 0x00102000ULL;
  constexpr u64 pt_hpa = 0x00103000ULL;

  Page root{};
  Page pdpt{};
  Page pd{};
  Page pt{};

  put_entry(root, 0, entry(kBitR | kBitW | kBitX, 0U, pdpt_hpa));
  put_entry(pdpt, 0, entry(kBitR | kBitW | kBitX, 0U, pd_hpa));
  put_entry(pd, 0, entry(kBitR | kBitW | kBitX, 0U, pt_hpa));
  // Kernel code page: R-X, write-back.
  put_entry(pt, 0, entry(kBitR | kBitX, 6U, 0x00200000ULL));
  // User code page under MBEC: R-XU, write-back.
  put_entry(pt, 1, entry(kBitR | kBitXu, 6U, 0x00201000ULL));

  auto source = std::make_shared<MemoryPageSource>();
  if (!source->add_page(root_hpa, root.data(), kTablePageBytes) ||
      !source->add_page(pdpt_hpa, pdpt.data(), kTablePageBytes) ||
      !source->add_page(pd_hpa, pd.data(), kTablePageBytes) ||
      !source->add_page(pt_hpa, pt.data(), kTablePageBytes)) {
    std::fprintf(stderr, "failed to load EPT pages\n");
    return 2;
  }

  TenantEpt tenant;
  tenant.tenant_id = 0;
  tenant.root_level = Level::Pml4;
  tenant.root_hpa = root_hpa;
  tenant.pages = source;

  AuditReport report = audit_tenant(tenant, PolicyConfig{});
  std::printf("expanded mappings: %zu, table pages walked: %zu, issues: %zu\n",
              report.mappings.size(), report.pages_walked, report.issues.size());
  for (const Issue& issue : report.issues) {
    std::printf("[%s] %s: %s\n",
                issue.severity == Severity::Error ? "ERROR" : "WARN",
                issue.code_name.c_str(), issue.message.c_str());
  }

  std::printf("audit verdict: %s\n", report.ok() ? "PASS" : "REJECT");
  return report.ok() ? 0 : 1;
}
