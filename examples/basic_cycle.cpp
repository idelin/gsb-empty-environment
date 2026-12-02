#include "profisafe_v26/session.hpp"

#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>

using namespace profisafe::v26;

namespace {

std::string hex(const std::vector<std::uint8_t>& frame) {
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < frame.size(); ++i) {
        if (i != 0) {
            out << ' ';
        }
        out << std::setw(2) << static_cast<unsigned>(frame[i]);
    }
    return out.str();
}

FParameterBlock example_parameters() {
    FParameterBlock parameters;
    parameters.f_check_i_par = true;
    parameters.f_sil = SilLevel::Sil3;
    parameters.f_crc_length = CrcLength::Crc24;
    parameters.f_crc_seed = true;
    parameters.f_block_id = 1;
    parameters.f_par_version = 1;
    parameters.f_source_add = 1;
    parameters.f_dest_add = 2;
    parameters.f_wd_time_ms = 150;
    parameters.f_i_par_crc = 0x01020304U;
    parameters.f_par_crc = calculate_f_par_crc(parameters);
    return parameters;
}

} // namespace

int main() {
    const FParameterBlock parameters = example_parameters();
    SafetyChannel host(parameters, Role::FHost, 0);
    SafetyChannel device(parameters, Role::FDevice, 0);

    const std::vector<std::uint8_t> host_data = {0x01U, 0x02U, 0x03U};
    const std::vector<std::uint8_t> device_data = {0x10U, 0x20U, 0x30U};

    for (unsigned cycle = 0; cycle < 4; ++cycle) {
        const std::uint64_t now_ms = static_cast<std::uint64_t>(cycle + 1U) * 20U;

        std::vector<std::uint8_t> host_pdu = host.build_outgoing(host_data, now_ms);
        AcceptResult device_result = device.accept_incoming(host_pdu, now_ms);

        std::vector<std::uint8_t> device_pdu =
            device.build_outgoing(device_data, now_ms);
        AcceptResult host_result = host.accept_incoming(device_pdu, now_ms);

        std::cout << "cycle=" << cycle
                  << " host_ok=" << device_result.accepted
                  << " device_ok=" << host_result.accepted
                  << " mnr=" << host_result.mnr
                  << " host_pdu=" << hex(host_pdu)
                  << " device_pdu=" << hex(device_pdu) << '\n';
    }

    std::cout << "fv_activated=" << host.fv_activated()
              << " accepted=" << host.accepted_frame_count() << '\n';
    return host.fv_activated() ? 1 : 0;
}
