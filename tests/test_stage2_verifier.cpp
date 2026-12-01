#include "arm64/stage2_verifier.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace s2 = arm64::stage2;

namespace {

int failures = 0;

#define CHECK(condition)                                                     \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: "         \
                << #condition << '\n';                                       \
      ++failures;                                                            \
    }                                                                        \
  } while (false)

std::uint8_t shift_for(s2::Granule granule) {
  switch (granule) {
    case s2::Granule::k4KiB:
      return 12U;
    case s2::Granule::k16KiB:
      return 14U;
    case s2::Granule::k64KiB:
      return 16U;
  }
  return 12U;
}

std::uint8_t stride_for(s2::Granule granule) {
  switch (granule) {
    case s2::Granule::k4KiB:
      return 9U;
    case s2::Granule::k16KiB:
      return 11U;
    case s2::Granule::k64KiB:
      return 13U;
  }
  return 9U;
}

std::uint64_t granule_size(s2::Granule granule) {
  switch (granule) {
    case s2::Granule::k4KiB:
      return 4096ULL;
    case s2::Granule::k16KiB:
      return 16384ULL;
    case s2::Granule::k64KiB:
      return 65536ULL;
  }
  return 4096ULL;
}

std::uint64_t make_vtcr(s2::Granule granule, std::uint8_t input_bits,
                        std::uint8_t sl0, std::uint8_t ps,
                        bool vmid16) {
  std::uint64_t tg0 = 0;
  switch (granule) {
    case s2::Granule::k4KiB:
      tg0 = 0;
      break;
    case s2::Granule::k16KiB:
      tg0 = 2;
      break;
    case s2::Granule::k64KiB:
      tg0 = 1;
      break;
  }
  const std::uint64_t t0sz = 64U - input_bits;
  return t0sz | (static_cast<std::uint64_t>(sl0) << 6U) |
         (tg0 << 14U) | (static_cast<std::uint64_t>(ps) << 16U) |
         (vmid16 ? (1ULL << 19U) : 0U);
}

std::uint64_t make_vttbr(std::uint16_t vmid, std::uint64_t baddr) {
  return (static_cast<std::uint64_t>(vmid) << 48U) | baddr;
}

std::uint64_t block_size(s2::Granule granule, std::uint8_t level) {
  return std::uint64_t{1}
         << (static_cast<unsigned>(shift_for(granule)) +
             static_cast<unsigned>(stride_for(granule)) *
                 static_cast<unsigned>(3U - level));
}

std::vector<std::uint8_t> blank_page(s2::Granule granule) {
  return std::vector<std::uint8_t>(
      static_cast<std::size_t>(granule_size(granule)), 0U);
}

void set_entry(std::vector<std::uint8_t>& page, std::size_t index,
               std::uint64_t descriptor) {
  const std::size_t offset = index * 8U;
  if (offset + 8U > page.size()) {
    throw std::out_of_range("entry index");
  }
  s2::write_little_endian_u64(page.data() + offset, descriptor);
}

void dump_report(const s2::VerificationReport& report) {
  for (const s2::Diagnostic& diagnostic : report.diagnostics) {
    std::cerr << "  " << s2::to_string(diagnostic.code) << " at level "
              << static_cast<unsigned>(diagnostic.level) << " IPA 0x"
              << std::hex << diagnostic.ipa << " PA 0x" << diagnostic.pa
              << std::dec << ": " << diagnostic.message << '\n';
  }
}

std::uint64_t table_descriptor(std::uint64_t next_pa) {
  return next_pa | 3ULL;
}

std::uint64_t make_leaf(std::uint64_t pa, s2::Granule granule,
                        std::uint8_t level, std::uint8_t s2ap,
                        std::uint8_t xn, std::uint8_t memattr,
                        bool contiguous = false, bool access_flag = true) {
  const bool page = level == 3U;
  std::uint64_t descriptor = pa | (page ? 3ULL : 1ULL);
  descriptor |= static_cast<std::uint64_t>(memattr) << 2U;
  descriptor |= static_cast<std::uint64_t>(s2ap) << 6U;
  if (access_flag) {
    descriptor |= 1ULL << 10U;
  }
  descriptor |= static_cast<std::uint64_t>(xn) << 53U;
  if (contiguous) {
    descriptor |= 1ULL << 52U;
  }
  const std::uint64_t address_bits =
      ((1ULL << 48U) - 1U) & ~(granule_size(granule) - 1U);
  descriptor &= ~address_bits;
  descriptor |= pa & address_bits;
  return descriptor;
}

void test_4k_concatenated_root() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t baddr = 0x80000000ULL;
  s2::PhysicalPageStore pages;

  auto root0 = blank_page(granule);
  auto root1 = blank_page(granule);
  set_entry(root0, 0,
            make_leaf(0x100000000ULL, granule, 1U, 1U, 2U, 0xFU));
  set_entry(root1, 0,
            make_leaf(0x200000000ULL, granule, 1U, 1U, 2U, 0xFU));
  CHECK(pages.add_page(baddr, root0));
  CHECK(pages.add_page(baddr + granule_size(granule), root1));

  const std::uint64_t vtcr =
      make_vtcr(granule, 40U, 1U, 5U, false);
  const s2::VtcrDecodeResult decoded = s2::decode_vtcr(vtcr);
  CHECK(decoded.ok());
  CHECK(decoded.value.has_value());
  if (decoded.value.has_value()) {
    CHECK(decoded.value->initial_table_count == 2U);
    CHECK(decoded.value->initial_level == 1U);
    CHECK(decoded.value->baddr_alignment == 8192U);
  }

  s2::VmImage image;
  image.name = "4k-concat";
  image.vtcr = vtcr;
  image.vttbr = make_vttbr(0x11U, baddr);
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages);
  if (!report.ok()) {
    dump_report(report);
  }
  CHECK(report.ok());
  CHECK(report.mappings.size() == 2U);
}

void test_16k_concatenated_root() {
  constexpr s2::Granule granule = s2::Granule::k16KiB;
  const std::uint64_t baddr = 0x10000000ULL;
  s2::PhysicalPageStore pages;
  for (std::uint64_t index = 0; index < 16U; ++index) {
    auto root = blank_page(granule);
    if (index == 0U) {
      set_entry(root, 0,
                make_leaf(0x100000000ULL, granule, 2U, 1U, 2U, 0xFU));
    }
    CHECK(pages.add_page(baddr + index * granule_size(granule), root));
  }

  const std::uint64_t vtcr =
      make_vtcr(granule, 40U, 1U, 5U, false);
  const s2::VtcrDecodeResult decoded = s2::decode_vtcr(vtcr);
  CHECK(decoded.ok());
  if (decoded.value.has_value()) {
    CHECK(decoded.value->initial_table_count == 16U);
    CHECK(decoded.value->initial_level == 2U);
  }

  s2::VmImage image;
  image.name = "16k-concat";
  image.vtcr = vtcr;
  image.vttbr = make_vttbr(0x12U, baddr);
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages);
  CHECK(report.ok());
  CHECK(report.mappings.size() == 1U);
  if (!report.mappings.empty()) {
    CHECK(report.mappings[0].size == block_size(granule, 2U));
  }
}

void test_64k_concatenated_root() {
  constexpr s2::Granule granule = s2::Granule::k64KiB;
  const std::uint64_t baddr = 0x01000000ULL;
  s2::PhysicalPageStore pages;
  for (std::uint64_t index = 0; index < 16U; ++index) {
    auto root = blank_page(granule);
    if (index == 0U) {
      set_entry(root, 0,
                make_leaf(0x100000000ULL, granule, 2U, 1U, 2U, 0xFU));
    }
    CHECK(pages.add_page(baddr + index * granule_size(granule), root));
  }

  const std::uint64_t vtcr =
      make_vtcr(granule, 46U, 1U, 5U, true);
  const s2::VtcrDecodeResult decoded = s2::decode_vtcr(vtcr);
  CHECK(decoded.ok());
  if (decoded.value.has_value()) {
    CHECK(decoded.value->initial_table_count == 16U);
    CHECK(decoded.value->initial_level == 2U);
  }

  s2::VmImage image;
  image.name = "64k-concat";
  image.vtcr = vtcr;
  image.vttbr = make_vttbr(0x1234U, baddr);
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages);
  CHECK(report.ok());
  CHECK(report.mappings.size() == 1U);
  if (!report.mappings.empty()) {
    CHECK(report.mappings[0].size == block_size(granule, 2U));
    CHECK(report.mappings[0].vmid == 0x1234U);
  }
}

void test_baddr_alignment() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t vtcr = make_vtcr(granule, 40U, 1U, 5U, false);
  const s2::VtcrDecodeResult vtcr_result = s2::decode_vtcr(vtcr);
  CHECK(vtcr_result.value.has_value());
  if (!vtcr_result.value.has_value()) {
    return;
  }
  CHECK(vtcr_result.value->initial_table_count == 2U);

  const s2::VttbrDecodeResult bad =
      s2::decode_vttbr(make_vttbr(1U, 0x80001000ULL), *vtcr_result.value);
  CHECK(!bad.ok());
  CHECK(!bad.diagnostics.empty());
  bool found = false;
  for (const s2::Diagnostic& diagnostic : bad.diagnostics) {
    found = found ||
            diagnostic.code == s2::DiagnosticCode::baddr_misaligned;
  }
  CHECK(found);

  const s2::VttbrDecodeResult good =
      s2::decode_vttbr(make_vttbr(1U, 0x80002000ULL), *vtcr_result.value);
  CHECK(good.ok());
}

void test_vmid_alias_batch() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t vtcr = make_vtcr(granule, 48U, 2U, 5U, false);
  const std::uint64_t baddr0 = 0x80000000ULL;
  const std::uint64_t baddr1 = 0x80010000ULL;
  s2::PhysicalPageStore pages;
  CHECK(pages.add_page(baddr0, blank_page(granule)));
  CHECK(pages.add_page(baddr1, blank_page(granule)));

  s2::VmImage first;
  first.name = "first";
  first.vtcr = vtcr;
  first.vttbr = make_vttbr(0x0022U, baddr0);

  s2::VmImage second;
  second.name = "alias";
  second.vtcr = vtcr;
  second.vttbr = make_vttbr(0xAB22U, baddr1);

  const s2::BatchVerificationReport report =
      s2::verify_stage2_batch({first, second}, pages);
  CHECK(!report.ok());
  CHECK(report.has_code(s2::DiagnosticCode::vmid_alias));
  CHECK(report.mappings_by_vmid.count(0x22U) == 1U);
}

void test_contiguous_mismatch() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t baddr = 0x80000000ULL;
  const std::uint64_t l1_pa = baddr + 0x1000ULL;
  const std::uint64_t l2_pa = baddr + 0x2000ULL;
  const std::uint64_t l3_pa = baddr + 0x3000ULL;
  const std::uint64_t output_base = 0x200000000ULL;

  auto root = blank_page(granule);
  auto l1 = blank_page(granule);
  auto l2 = blank_page(granule);
  auto l3 = blank_page(granule);
  set_entry(root, 0, table_descriptor(l1_pa));
  set_entry(l1, 0, table_descriptor(l2_pa));
  set_entry(l2, 0, table_descriptor(l3_pa));
  for (std::size_t index = 0; index < 16U; ++index) {
    std::uint64_t pa = output_base + index * granule_size(granule);
    if (index == 9U) {
      pa += granule_size(granule);
    }
    set_entry(l3, index,
              make_leaf(pa, granule, 3U, 1U, 2U, 0xFU, true));
  }

  s2::PhysicalPageStore pages;
  CHECK(pages.add_page(baddr, root));
  CHECK(pages.add_page(l1_pa, l1));
  CHECK(pages.add_page(l2_pa, l2));
  CHECK(pages.add_page(l3_pa, l3));

  s2::VmImage image;
  image.name = "contiguous";
  image.vtcr = make_vtcr(granule, 48U, 2U, 5U, false);
  image.vttbr = make_vttbr(3U, baddr);
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages);
  CHECK(!report.ok());
  CHECK(report.has_code(s2::DiagnosticCode::contiguous_pa_mismatch));

  set_entry(l3, 9U,
            make_leaf(output_base + 9U * granule_size(granule), granule, 3U,
                      1U, 2U, 0xEU, true));
  s2::PhysicalPageStore attr_pages;
  CHECK(attr_pages.add_page(baddr, root));
  CHECK(attr_pages.add_page(l1_pa, l1));
  CHECK(attr_pages.add_page(l2_pa, l2));
  CHECK(attr_pages.add_page(l3_pa, l3));
  const s2::VerificationReport attr_report =
      s2::verify_stage2(image, attr_pages);
  CHECK(!attr_report.ok());
  CHECK(attr_report.has_code(s2::DiagnosticCode::contiguous_attr_mismatch));
}

void test_block_cross_tenant() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t baddr = 0x80000000ULL;
  const std::uint64_t block_pa = 0x100000000ULL;
  auto root = blank_page(granule);
  set_entry(root, 0,
            make_leaf(block_pa, granule, 1U, 1U, 2U, 0xFU));

  s2::PhysicalPageStore pages;
  CHECK(pages.add_page(baddr, root));

  s2::VmImage image;
  image.name = "block-cross-tenant";
  image.vtcr = make_vtcr(granule, 40U, 1U, 5U, false);
  image.vttbr = make_vttbr(4U, baddr);
  image.owned_pa.push_back(
      s2::AddressRange{block_pa, block_size(granule, 1U)});

  s2::ValidationPolicy policy;
  policy.host_reserved.push_back(
      s2::AddressRange{block_pa, granule_size(granule)});
  policy.forbidden_pa.push_back(s2::AddressRange{
      block_pa + block_size(granule, 1U) - granule_size(granule),
      granule_size(granule)});
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages, policy);
  CHECK(!report.ok());
  CHECK(report.has_code(s2::DiagnosticCode::host_frame_overlap));
  CHECK(report.has_code(s2::DiagnosticCode::cross_tenant_overlap));
}

void test_block_misaligned() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t baddr = 0x80000000ULL;
  const std::uint64_t block_pa = 0x100000000ULL + 0x200000ULL;
  auto root = blank_page(granule);
  set_entry(root, 0,
            make_leaf(block_pa, granule, 1U, 1U, 2U, 0xFU));

  s2::PhysicalPageStore pages;
  CHECK(pages.add_page(baddr, root));

  s2::VmImage image;
  image.name = "misaligned-block";
  image.vtcr = make_vtcr(granule, 40U, 1U, 5U, false);
  image.vttbr = make_vttbr(5U, baddr);
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages);
  CHECK(!report.ok());
  CHECK(report.has_code(s2::DiagnosticCode::block_misaligned));
}

void test_page_table_loop() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t baddr = 0x80000000ULL;
  auto root = blank_page(granule);
  set_entry(root, 0, table_descriptor(baddr));

  s2::PhysicalPageStore pages;
  CHECK(pages.add_page(baddr, root));

  s2::VmImage image;
  image.name = "loop";
  image.vtcr = make_vtcr(granule, 48U, 2U, 5U, false);
  image.vttbr = make_vttbr(6U, baddr);
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages);
  CHECK(!report.ok());
  CHECK(report.has_code(s2::DiagnosticCode::table_loop));
}

void test_permissions_and_attributes() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t baddr = 0x80000000ULL;
  const std::uint64_t l1_pa = baddr + 0x1000ULL;
  const std::uint64_t l2_pa = baddr + 0x2000ULL;
  const std::uint64_t l3_pa = baddr + 0x3000ULL;
  const std::uint64_t output_pa = 0x200000000ULL;

  auto root = blank_page(granule);
  auto l1 = blank_page(granule);
  auto l2 = blank_page(granule);
  auto l3 = blank_page(granule);
  set_entry(root, 0, table_descriptor(l1_pa));
  set_entry(l1, 0, table_descriptor(l2_pa));
  set_entry(l2, 0, table_descriptor(l3_pa));
  set_entry(l3, 0,
            make_leaf(output_pa, granule, 3U, 3U, 0U, 0x0U));

  s2::PhysicalPageStore pages;
  CHECK(pages.add_page(baddr, root));
  CHECK(pages.add_page(l1_pa, l1));
  CHECK(pages.add_page(l2_pa, l2));
  CHECK(pages.add_page(l3_pa, l3));

  s2::VmImage image;
  image.name = "permissions";
  image.vtcr = make_vtcr(granule, 48U, 2U, 5U, false);
  image.vttbr = make_vttbr(7U, baddr);
  s2::ValidationPolicy policy;
  policy.allow_device_memory = false;
  policy.host_shared.push_back(
      s2::AddressRange{output_pa, granule_size(granule)});
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages, policy);
  CHECK(!report.ok());
  CHECK(report.has_code(s2::DiagnosticCode::writable_executable));
  CHECK(report.has_code(s2::DiagnosticCode::host_shared_writable));
  CHECK(report.has_code(s2::DiagnosticCode::device_memory_rejected));
}

void test_memattr_and_output_range() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t baddr = 0x80000000ULL;
  const std::uint64_t block_pa = 0x100000000ULL;
  auto root = blank_page(granule);
  set_entry(root, 0,
            make_leaf(block_pa, granule, 1U, 1U, 2U, 0xFU));

  s2::PhysicalPageStore pages;
  CHECK(pages.add_page(baddr, root));

  s2::VmImage image;
  image.name = "memattr";
  image.vtcr = make_vtcr(granule, 40U, 1U, 4U, false);
  image.vttbr = make_vttbr(9U, baddr);
  s2::ValidationPolicy policy;
  policy.expected_device_pa.push_back(
      s2::AddressRange{block_pa, block_size(granule, 1U)});
  const s2::VerificationReport report =
      s2::verify_stage2(image, pages, policy);
  CHECK(!report.ok());
  CHECK(report.has_code(s2::DiagnosticCode::invalid_memattr));

  s2::VmImage high_pa_image;
  high_pa_image.name = "out-of-range";
  high_pa_image.vtcr = make_vtcr(granule, 40U, 1U, 2U, false);
  high_pa_image.vttbr = make_vttbr(10U, baddr);
  auto high_root = blank_page(granule);
  set_entry(high_root, 0,
            make_leaf(0x100000000000ULL, granule, 1U, 1U, 2U, 0xFU));
  s2::PhysicalPageStore high_pages;
  CHECK(high_pages.add_page(baddr, high_root));
  const s2::VerificationReport high_report =
      s2::verify_stage2(high_pa_image, high_pages);
  CHECK(!high_report.ok());
  CHECK(high_report.has_code(s2::DiagnosticCode::output_out_of_range));
}

void test_decode_errors() {
  constexpr s2::Granule granule = s2::Granule::k4KiB;
  const std::uint64_t reserved =
      make_vtcr(granule, 48U, 2U, 5U, false) | (1ULL << 32U);
  const s2::VtcrDecodeResult reserved_result = s2::decode_vtcr(reserved);
  CHECK(!reserved_result.ok());
  bool found_reserved = false;
  for (const s2::Diagnostic& diagnostic : reserved_result.diagnostics) {
    found_reserved =
        found_reserved ||
        diagnostic.code == s2::DiagnosticCode::reserved_vtcr_bits;
  }
  CHECK(found_reserved);

  const std::uint64_t bad_sl0 =
      make_vtcr(granule, 40U, 2U, 5U, false);
  const s2::VtcrDecodeResult bad_sl0_result = s2::decode_vtcr(bad_sl0);
  CHECK(!bad_sl0_result.ok());

  const std::uint64_t high_ps_vtcr =
      make_vtcr(granule, 40U, 1U, 2U, false);
  const s2::VtcrDecodeResult high_ps_result =
      s2::decode_vtcr(high_ps_vtcr);
  if (high_ps_result.value.has_value()) {
    const s2::VttbrDecodeResult out_of_range = s2::decode_vttbr(
        make_vttbr(8U, 0x10000000000ULL), *high_ps_result.value);
    CHECK(!out_of_range.ok());
  }
}

}  // namespace

int main() {
  try {
    test_4k_concatenated_root();
    test_16k_concatenated_root();
    test_64k_concatenated_root();
    test_baddr_alignment();
    test_vmid_alias_batch();
    test_contiguous_mismatch();
    test_block_cross_tenant();
    test_block_misaligned();
    test_page_table_loop();
    test_permissions_and_attributes();
    test_memattr_and_output_range();
    test_decode_errors();
  } catch (const std::exception& exception) {
    std::cerr << "uncaught exception: " << exception.what() << '\n';
    return 2;
  }

  if (failures != 0) {
    std::cerr << failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "all stage-2 verifier tests passed\n";
  return 0;
}
