#include "ffa_verify/ffa_verify.hpp"

#include <iostream>

using namespace ffa_verify;

int main() {
    DescriptorSpec spec;
    spec.sender_id = 0x1000U;
    spec.handle = 0x1000ULL;
    spec.tag = 0x2000ULL;
    spec.endpoints.push_back(EndpointSpec{
        0x3001U,
        DataAccess::ReadWrite,
        false,
        {AddressRange{0x80000000ULL, 2U, 0U}}});

    const TransactionKind kind = TransactionKind::Lend;
    std::vector<std::uint8_t> wire = build_descriptor(spec, kind);

    ParseResult parsed =
        parse_and_verify(wire.data(), wire.size(), kind);
    if (!parsed.ok()) {
        std::cerr << "descriptor rejected: "
                  << error_code_name(parsed.status.code) << ": "
                  << parsed.status.detail << '\n';
        return 1;
    }

    MemoryRegistry registry;
    SubmitOutcome submitted = registry.submit(parsed.transaction, kind);
    if (!submitted.ok()) {
        std::cerr << "submit rejected: "
                  << error_code_name(submitted.status.code) << '\n';
        return 1;
    }

    if (!registry.retrieve({submitted.handle, spec.tag, 0x3001U,
                            DataAccess::ReadOnly, false}).ok()) {
        return 1;
    }
    if (!registry.relinquish({submitted.handle, 0x3001U}).ok()) {
        return 1;
    }
    if (!registry.reclaim({submitted.handle, spec.sender_id}).ok()) {
        return 1;
    }

    std::cout << "FF-A lend lifecycle verified for handle 0x" << std::hex
              << submitted.handle << '\n';
    return 0;
}
