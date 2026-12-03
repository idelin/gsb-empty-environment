// SPDX-License-Identifier: MIT
//
// Reference integration: device security management agent driving the DOE
// mailbox library against a simulated PCIe DOE endpoint.
//
// Build: cmake --build build --target doe_agent_demo
// Run:   ./build/doe_agent_demo
//
// In a real deployment, replace SimulatedDoeDevice with a ConfigSpaceIo
// implementation that performs 32-bit config-space accesses to the DOE
// extended capability registers (Linux sysfs config file, VFIO, or a secure
// proxy register window). The agent and library code are transport agnostic.

#include "doe/agent.hpp"
#include "doe/discovery.hpp"
#include "doe/mailbox.hpp"
#include "doe/session.hpp"
#include "doe/whitelist.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace doe;

namespace {

int g_failures = 0;
std::mutex g_print_mutex;

void section(const std::string& title) {
    std::lock_guard<std::mutex> lock(g_print_mutex);
    std::cout << "\n=== " << title << " ===\n";
}

void check(bool condition, const std::string& label) {
    std::lock_guard<std::mutex> lock(g_print_mutex);
    if (condition) {
        std::cout << "[PASS] " << label << "\n";
    } else {
        ++g_failures;
        std::cout << "[FAIL] " << label << "\n";
    }
}

void printSecurityEvents(const DoeSecurityAgent& agent,
                         const std::string& tag) {
    std::lock_guard<std::mutex> lock(g_print_mutex);
    for (const AuditEvent& event : agent.auditLog().events()) {
        if (event.category == AuditCategory::PolicyDenied ||
            event.category == AuditCategory::FrameRejected ||
            event.category == AuditCategory::DeviceError ||
            event.category == AuditCategory::LeaseContention ||
            event.category == AuditCategory::IoError) {
            std::cout << "  audit[" << tag << "] " << event.oneLine() << "\n";
        }
    }
}

std::shared_ptr<SimulatedDoeDevice> makeSecureDevice(
    const std::vector<ProtocolId>& advertised) {
    auto device = std::make_shared<SimulatedDoeDevice>();
    device->setResponder(std::make_shared<LambdaResponder>(
        [advertised](const DoeDataObject& request)
        -> Result<DoeDataObject> {
            if (request.protocol() ==
                ProtocolId{spec::kPciSigVendorId, spec::kTypeDiscovery}) {
                std::uint8_t index =
                    request.payload.empty() ? 0U : request.payload[0];
                return makeDiscoveryResponse(advertised, index);
            }
            if (request.protocol() == ProtocolId{0x51A7U, 0x10U}) {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = {'L', 'I', 'N', 'K', 'S', 'E', 'C', '!'};
                response.header.length_dwords =
                    spec::kHeaderDwords +
                    static_cast<std::uint32_t>(response.payload.size() / 4U);
                return response;
            }
            if (request.protocol() ==
                ProtocolId{spec::kPciSigVendorId, spec::kTypeSpdm}) {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = request.payload;
                response.header.length_dwords = request.header.length_dwords;
                return response;
            }
            return Result<DoeDataObject>(ErrorCode::ProtocolNotAllowed,
                                          "device has no handler for protocol");
        }));
    return device;
}

AgentConfig demoConfig() {
    AgentConfig config;
    config.policy.whitelist = ProtocolWhitelist::secureDefaults();
    // The deployment explicitly authorizes the vendor-specific link-security
    // negotiation object in addition to the PCI-SIG canonical protocols.
    config.policy.whitelist.allow(0x51A7U, 0x10U);
    config.policy.limits = PolicyLimits{}; // spec ceiling (1 MiB)
    config.poll.max_status_polls = 2000;
    config.poll.yield_every = 0;
    config.poll.lease_timeout_ms = 10000;
    return config;
}

std::vector<std::uint8_t> dwPayload(std::uint32_t tag, std::uint32_t value) {
    std::vector<std::uint8_t> payload(8);
    payload[0] = static_cast<std::uint8_t>(tag & 0xFFU);
    payload[1] = static_cast<std::uint8_t>((tag >> 8) & 0xFFU);
    payload[2] = static_cast<std::uint8_t>((tag >> 16) & 0xFFU);
    payload[3] = static_cast<std::uint8_t>((tag >> 24) & 0xFFU);
    payload[4] = static_cast<std::uint8_t>(value & 0xFFU);
    payload[5] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    payload[6] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    payload[7] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
    return payload;
}

} // namespace

int main() {
    std::cout << "PCIe DOE mailbox security library - agent integration demo\n";
    std::cout << "Library: doe (C++17)  wire: PCIe DOE r6.0 style 2-DW header\n";

    const std::vector<ProtocolId> advertised = {
        {spec::kPciSigVendorId, spec::kTypeDiscovery},
        {spec::kPciSigVendorId, spec::kTypeSpdm},
        {spec::kPciSigVendorId, spec::kTypeCma},
        {0x51A7U, 0x10U}};

    // ---- Scenario 1: DOE Discovery enumeration ---------------------------
    section("1. DOE Discovery + whitelist cross-check");
    {
        auto device = makeSecureDevice(advertised);
        DoeSecurityAgent agent(*device, demoConfig());
        auto discovered = agent.discover("security-agent");
        check(discovered.ok(), "Discovery walk completed");
        if (discovered.ok()) {
            std::cout << "  device advertised " << discovered.value().size()
                      << " protocol object(s):\n";
            for (const ProtocolId& id : discovered.value()) {
                std::cout << "    - Vendor=0x" << std::hex
                          << static_cast<unsigned>(id.vendor_id)
                          << " Type=0x"
                          << static_cast<unsigned>(id.type) << std::dec
                          << "\n";
            }
            bool all_authorized = true;
            for (const ProtocolId& id : discovered.value()) {
                if (!demoConfig().policy.whitelist.allows(id)) {
                    all_authorized = false;
                }
            }
            check(all_authorized,
                  "all discovered (Vendor,Type) pairs are whitelisted");
        }
        check(agent.auditLog().count(AuditCategory::PolicyDenied) == 0,
              "no policy denials during discovery");
    }

    // ---- Scenario 2: authorized secure negotiation ----------------------
    section("2. Authorized link-security negotiation (0x51A7:0x10)");
    {
        auto device = makeSecureDevice(advertised);
        DoeSecurityAgent agent(*device, demoConfig());
        auto response =
            agent.exchange("security-agent", ProtocolId{0x51A7U, 0x10U},
                           dwPayload(0x53454331U, 0x00000001U));
        check(response.ok(), "authorized negotiation exchange succeeded");
        if (response.ok()) {
            const std::vector<std::uint8_t> expected = {'L', 'I', 'N', 'K',
                                                        'S', 'E', 'C', '!'};
            check(response.value().payload == expected,
                  "response object payload intact and boundary-valid");
            std::cout << "  negotiated object: "
                      << response.value().protocol().str() << ", "
                      << response.value().header.length_dwords
                      << " DW total, payload "
                      << response.value().payload.size() << " bytes\n";
        }
        check(agent.auditLog().count(AuditCategory::ObjectAccepted) >= 1,
              "acceptance audit event recorded");
    }

    // ---- Scenario 3: unauthorized protocol on the request path ----------
    section("3. Unauthorized protocol negotiation blocked (0xBADF:0x09)");
    {
        auto device = makeSecureDevice(advertised);
        DoeSecurityAgent agent(*device, demoConfig());
        auto result = agent.exchange("untrusted-management-client",
                                     ProtocolId{0xBADF, 0x09},
                                     dwPayload(0xEBADF00D, 0));
        check(!result.ok(), "unauthorized request rejected");
        check(result.code() == ErrorCode::VendorNotAllowed,
              "rejection reason is VendorNotAllowed");
        check(device->transactionCount() == 0,
              "malicious request never touched the DOE mailbox");
        printSecurityEvents(agent, "deny-req");
    }

    // ---- Scenario 4: device returns an unauthorized protocol -------------
    section("4. Device response spoofs unauthorized protocol -> dropped");
    {
        auto device = std::make_shared<SimulatedDoeDevice>();
        device->setResponder(std::make_shared<LambdaResponder>(
            [](const DoeDataObject& request) -> Result<DoeDataObject> {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = request.payload;
                response.header.length_dwords = request.header.length_dwords;
                return response;
            }));
        device->setFault(SimulatedDoeDevice::Fault::UnauthorizedProtocol);
        DoeSecurityAgent agent(*device, demoConfig());
        auto result = agent.exchange("security-agent",
                                    ProtocolId{spec::kPciSigVendorId,
                                               spec::kTypeSpdm},
                                    dwPayload(1, 1));
        check(!result.ok(), "unauthorized response rejected");
        check(result.code() == ErrorCode::VendorNotAllowed,
              "response whitelist gate fired");
        printSecurityEvents(agent, "deny-rsp");
    }

    // ---- Scenario 5: malformed / truncated fragment ---------------------
    section("5. Malformed fragment (declared length beyond delivered DWs)");
    {
        auto device = std::make_shared<SimulatedDoeDevice>();
        device->setResponder(std::make_shared<LambdaResponder>(
            [](const DoeDataObject& request) -> Result<DoeDataObject> {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                // 16-byte payload -> 6 DW frame; the TruncateResponse fault
                // drops the tail DWs while the header still declares 6 DW.
                response.payload = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02,
                                     0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                                     0x09, 0x0A, 0x0B, 0x0C};
                response.header.length_dwords = request.header.length_dwords;
                return response;
            }));
        device->setFault(SimulatedDoeDevice::Fault::TruncateResponse);
        DoeSecurityAgent agent(*device, demoConfig());
        auto result = agent.exchange("security-agent",
                                    ProtocolId{spec::kPciSigVendorId,
                                               spec::kTypeSpdm},
                                    dwPayload(1, 1));
        check(!result.ok(), "truncated object rejected");
        check(result.code() == ErrorCode::TruncatedObject ||
                  result.code() == ErrorCode::TruncatedHeader,
              "boundary/length error classified");
        printSecurityEvents(agent, "malformed");
    }

    // ---- Scenario 6: concurrent parties, interleaved requests ------------
    section("6. Concurrent parties with interleaved mailbox access");
    {
        auto device = std::make_shared<SimulatedDoeDevice>();
        device->setResponder(std::make_shared<LambdaResponder>(
            [](const DoeDataObject& request) -> Result<DoeDataObject> {
                DoeDataObject response;
                response.header.protocol = request.protocol();
                response.payload = request.payload;
                response.header.length_dwords = request.header.length_dwords;
                return response;
            }));
        DoeSecurityAgent agent(*device, demoConfig());

        constexpr int kParties = 6;
        constexpr int kExchanges = 12;
        std::atomic<int> mismatches{0};
        std::vector<std::thread> pool;
        for (int party = 0; party < kParties; ++party) {
            pool.emplace_back([&, party] {
                const std::string name = "party-" + std::to_string(party);
                for (int i = 0; i < kExchanges; ++i) {
                    const auto payload =
                        dwPayload(0x49534F4cU,
                                  static_cast<std::uint32_t>(party * 1000 + i));
                    auto result = agent.exchange(
                        name,
                        ProtocolId{spec::kPciSigVendorId, spec::kTypeSpdm},
                        payload);
                    if (!result.ok() || result.value().payload != payload) {
                        ++mismatches;
                    }
                }
            });
        }
        for (std::thread& thread : pool) {
            thread.join();
        }
        check(mismatches.load() == 0,
              "all 72 concurrent exchanges returned their own object");
        check(agent.auditLog().count(AuditCategory::ObjectAccepted) ==
                  static_cast<std::size_t>(kParties * kExchanges),
              "one accepted audit record per isolated exchange");
        std::cout << "  sessions serialized by exclusive mailbox lease; "
                     "per-session reassembly buffers prevented cross-party "
                     "fragment pollution\n";
    }

    section("Summary");
    if (g_failures == 0) {
        std::cout << "All demo scenarios passed. The library enforced length "
                     "boundaries, the Vendor/Protocol whitelist, and "
                     "session isolation under concurrency.\n";
        return 0;
    }
    std::cout << g_failures << " demo check(s) failed.\n";
    return 1;
}
