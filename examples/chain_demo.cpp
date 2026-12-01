#include "gic_its/gicv3_its.hpp"

#include <cstdio>

int main() {
    using namespace gic_its;

    GicIts its;
    constexpr std::uint64_t kCpu0GicrBase = 0x80000000ULL;
    std::uint32_t cpu0 = its.add_redistributor(kCpu0GicrBase, 1024U);

    its.send(make_mapd_command(0x100U, 0x90000000ULL, 3U));
    its.send(make_mapc_command(0U, its.redistributor(cpu0).gicr_base()));
    its.send(make_mapti_command(0x100U, 0U, kLpiMinIntid, 0U));

    Redistributor& cpu0_rd = its.redistributor(cpu0);
    cpu0_rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x20U));
    cpu0_rd.set_enable_lpis(true);
    cpu0_rd.set_running_priority(0xFFU);

    MsiResult msi = its.translate_msi(0x100U, 0U);
    std::printf("translate_msi: status=%u intid=%u rd=%u\n",
                static_cast<unsigned>(msi.status),
                static_cast<unsigned>(msi.intid),
                static_cast<unsigned>(msi.rd_index));

    std::optional<std::uint32_t> ack = cpu0_rd.ack_highest_lpi();
    std::printf("ack_highest_lpi: intid=%u (ack_count=%llu)\n",
                static_cast<unsigned>(ack.value_or(std::uint32_t{0})),
                static_cast<unsigned long long>(cpu0_rd.ack_count()));
    std::printf("library: %s\n", gic_its_version());
    return msi.delivered() && ack.has_value() ? 0 : 1;
}
