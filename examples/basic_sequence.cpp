#include "tdx/validation.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

int main() {
    constexpr tdx::TdId td = 0x1000000U;
    constexpr tdx::Gpa gpa = 0x40000000U;
    constexpr tdx::Frame hpa = 0x10000000U;

    tdx::TdxValidator validator;
    validator.register_vcpu(1U, td, 1U);

    std::vector<tdx::Seamcall> add_sequence;
    for (std::size_t index = 0U; index < tdx::kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * tdx::kSize4K;
        tdx::Seamcall call;
        call.op = tdx::SeamcallOp::PAGE_ADD;
        call.td = td;
        call.gpa = gpa + offset;
        call.hpa = hpa + offset;
        add_sequence.push_back(call);
    }
    for (const tdx::Seamcall& call : add_sequence) {
        const tdx::StepResult result = validator.apply(call);
        if (!result.ok()) {
            std::cerr << "ADD rejected at step " << result.step_index << ": "
                      << result.violations.front().detail << '\n';
            return 1;
        }
    }

    tdx::Seamcall promote;
    promote.op = tdx::SeamcallOp::PROMOTE;
    promote.td = td;
    promote.gpa = gpa;
    promote.hpa = hpa;
    promote.page_size = tdx::SeptPageSize::SIZE_2M;
    if (!validator.apply(promote).ok()) {
        std::cerr << "PROMOTE rejected\n";
        return 1;
    }

    tdx::Seamcall block;
    block.op = tdx::SeamcallOp::BLOCK;
    block.td = td;
    block.gpa = gpa;
    block.hpa = hpa;
    if (!validator.apply(block).ok()) {
        std::cerr << "BLOCK rejected\n";
        return 1;
    }

    tdx::Seamcall track;
    track.op = tdx::SeamcallOp::MEM_TRACK;
    track.td = td;
    if (!validator.apply(track).ok()) {
        std::cerr << "TRACK rejected\n";
        return 1;
    }
    validator.update_vcpu_epoch(1U, validator.td_epoch(td));

    tdx::Seamcall remove;
    remove.op = tdx::SeamcallOp::REMOVE;
    remove.td = td;
    remove.gpa = gpa;
    remove.hpa = hpa;
    const tdx::StepResult removed = validator.apply(remove);
    if (!removed.ok()) {
        std::cerr << "REMOVE rejected\n";
        return 1;
    }

    std::cout << "validated ADD(512), PROMOTE, BLOCK, TRACK, REMOVE at epoch "
              << validator.td_epoch(td) << '\n';
    return 0;
}
