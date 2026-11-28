#include "mpls/rsvp_te.hpp"

#include <cstdint>
#include <iostream>

int main() {
    using namespace mpls::rsvp;

    RsvpTeEngine engine;
    const NodeId a{1U};
    const NodeId b{2U};
    const NodeId c{3U};
    const NodeId x{4U};

    const LinkId ab = engine.topology().addLink(a, b, 1000U);
    static_cast<void>(engine.topology().addLink(b, c, 1000U));
    static_cast<void>(engine.topology().addLink(a, x, 1000U));
    static_cast<void>(engine.topology().addLink(x, c, 1000U));

    PathMessage path;
    path.session.tunnelId = 100U;
    path.session.extendedTunnelId = 1U;
    path.session.ingress = a;
    path.session.egress = c;
    path.lspId = 1U;
    path.bandwidth = 100U;
    path.attributes.setupPriority = 1U;
    path.attributes.holdingPriority = 1U;
    path.attributes.style = PathStyle::SharedExplicit;

    const EstablishResult established = engine.establish(path);
    if (!established.success) {
        std::cerr << "path setup failed: "
                  << static_cast<unsigned>(established.error) << '\n';
        return 1;
    }

    const BypassResult bypass =
        engine.installFacilityBypass(established.lsp, ab,
                                     ProtectionType::Link);
    if (!bypass.success) {
        std::cerr << "bypass setup failed\n";
        return 1;
    }

    PacketSimulator simulator(engine);
    if (!simulator.start(established.lsp)) {
        std::cerr << "simulation start failed\n";
        return 1;
    }
    simulator.failLink(ab);
    const bool delivered = simulator.run();

    std::cout << "normal labels:";
    for (const Label label : established.labels) {
        std::cout << ' ' << label.value;
    }
    std::cout << "\nFRR stack:";
    for (const Label label : bypass.plrStack) {
        std::cout << ' ' << label.value;
    }
    std::cout << "\ndelivered after link failure: "
              << (delivered ? "yes" : "no") << '\n';
    return delivered ? 0 : 1;
}
