#include "vtd/slpt.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>

namespace {

#define MODEL_CHECK(condition)                                                 \
    do {                                                                       \
        if (!(condition)) {                                                     \
            std::cerr << __FILE__ << ':' << __LINE__                            \
                      << ": MODEL_CHECK failed: " #condition "\n";             \
            return false;                                                      \
        }                                                                      \
    } while (false)

class Lcg {
public:
    explicit Lcg(std::uint64_t seed) : state_(seed) {}

    std::uint64_t next() noexcept {
        state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
        return state_;
    }

    std::size_t below(std::size_t bound) noexcept {
        return static_cast<std::size_t>(next() %
                                        static_cast<std::uint64_t>(bound));
    }

private:
    std::uint64_t state_;
};

struct PageModel {
    bool present = false;
    std::uint64_t hpa = 0ULL;
    vtd::Permissions permissions;
};

bool verify_pages(vtd::Slpt& slpt,
                  const std::array<PageModel, 1024>& model,
                  std::uint64_t iova_base,
                  std::uint64_t hpa_base) {
    for (std::size_t page = 0U; page < model.size(); ++page) {
        const std::uint64_t iova =
            iova_base + static_cast<std::uint64_t>(page) * vtd::kPage4K;
        vtd::MappingInfo info;
        const vtd::Status query_status = slpt.query(iova, info);

        if (!model[page].present) {
            MODEL_CHECK(query_status == vtd::Status::NotMapped);
            MODEL_CHECK(!info.present);
            continue;
        }

        MODEL_CHECK(query_status == vtd::Status::Ok);
        MODEL_CHECK(info.present);
        MODEL_CHECK(info.permissions == model[page].permissions);

        const std::uint64_t expected_hpa =
            hpa_base + static_cast<std::uint64_t>(page) * vtd::kPage4K;
        MODEL_CHECK(model[page].hpa == expected_hpa);

        vtd::Translation read = slpt.translate(iova, vtd::AccessType::Read, 1U);
        MODEL_CHECK(read.status == vtd::Status::Ok);
        MODEL_CHECK(read.hpa == expected_hpa);
    }
    return true;
}

bool run_model() {
    using namespace vtd;

    constexpr std::uint64_t kIovaBase = 0x800000ULL;
    constexpr std::uint64_t kHpaBase = 0x10000000ULL;
    constexpr std::size_t kPageCount = 1024U;

    Slpt slpt;
    std::array<PageModel, kPageCount> model{};

    MODEL_CHECK(slpt.map(kIovaBase, kHpaBase,
                         static_cast<std::uint64_t>(kPageCount) * kPage4K,
                         Permissions::read_write()) == Status::Ok);
    for (std::size_t page = 0U; page < kPageCount; ++page) {
        model[page].present = true;
        model[page].hpa =
            kHpaBase + static_cast<std::uint64_t>(page) * kPage4K;
        model[page].permissions = Permissions::read_write();
    }

    Lcg random(0x5A17C0DEULL);
    for (std::size_t iteration = 0U; iteration < 2000U; ++iteration) {
        const std::size_t start = random.below(kPageCount);
        const std::size_t maximum =
            std::min<std::size_t>(32U, kPageCount - start);
        const std::size_t count = 1U + random.below(maximum);
        const std::uint64_t iova =
            kIovaBase + static_cast<std::uint64_t>(start) * kPage4K;
        const std::uint64_t size =
            static_cast<std::uint64_t>(count) * kPage4K;

        const std::uint64_t operation = random.next() % 6ULL;
        if (operation == 0ULL) {
            bool any_present = false;
            for (std::size_t page = start; page < start + count; ++page) {
                any_present = any_present || model[page].present;
            }

            const std::uint64_t hpa = model[start].present
                                          ? model[start].hpa
                                          : kHpaBase +
                                                static_cast<std::uint64_t>(
                                                    start) *
                                                    kPage4K;
            const Status status =
                slpt.map(iova, hpa, size, Permissions::read_write());
            if (any_present) {
                MODEL_CHECK(status == Status::Overlap);
            } else {
                MODEL_CHECK(status == Status::Ok);
                for (std::size_t page = start; page < start + count; ++page) {
                    model[page].present = true;
                    model[page].hpa = kHpaBase +
                                      static_cast<std::uint64_t>(page) *
                                          kPage4K;
                    model[page].permissions = Permissions::read_write();
                }
            }
        } else if (operation == 1ULL) {
            bool all_present = true;
            for (std::size_t page = start; page < start + count; ++page) {
                all_present = all_present && model[page].present;
            }
            const Status status = slpt.unmap(iova, size);
            if (!all_present) {
                MODEL_CHECK(status == Status::NotMapped);
            } else {
                MODEL_CHECK(status == Status::Ok);
                for (std::size_t page = start; page < start + count; ++page) {
                    model[page] = PageModel{};
                }
            }
        } else if (operation == 2ULL || operation == 3ULL) {
            bool all_present = true;
            for (std::size_t page = start; page < start + count; ++page) {
                all_present = all_present && model[page].present;
            }
            const Permissions permissions =
                operation == 2ULL ? Permissions::read_only()
                                  : Permissions::read_write();
            const Status status = slpt.protect(iova, size, permissions);
            if (!all_present) {
                MODEL_CHECK(status == Status::NotMapped);
            } else {
                MODEL_CHECK(status == Status::Ok);
                for (std::size_t page = start; page < start + count; ++page) {
                    model[page].permissions = permissions;
                }
            }
        } else if (operation == 4ULL) {
            const std::size_t page = start;
            const std::uint64_t address =
                kIovaBase + static_cast<std::uint64_t>(page) * kPage4K;
            Translation translation =
                slpt.translate(address, AccessType::Read, 1U);
            if (model[page].present) {
                MODEL_CHECK(translation.status == Status::Ok);
                MODEL_CHECK(translation.hpa == model[page].hpa);
            } else {
                MODEL_CHECK(translation.status == Status::NotMapped);
                MODEL_CHECK(translation.fault == DmaFault::NotPresent);
            }
        } else {
            MODEL_CHECK(slpt.fence_invalidations() == Status::Ok);
        }

        MODEL_CHECK(slpt.validate_page_tables() == Status::Ok);
        MODEL_CHECK(verify_pages(slpt, model, kIovaBase, kHpaBase));
    }
    return true;
}

}  // namespace

int main() {
    if (!run_model()) {
        return 1;
    }
    std::cout << "model tests passed\n";
    return 0;
}
