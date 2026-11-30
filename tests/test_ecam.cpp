#include "pcie_ecam.hpp"

#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line)
{
    if (!condition) {
        std::printf("FAIL %s:%d: %s\n", file, line, expression);
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

void checkStatus(pcie::Status actual, pcie::Status expected, const char* expression, int line)
{
    if (actual != expected) {
        std::printf("FAIL %s:%d: %s -> %d (%s), expected %d (%s)\n",
                    __FILE__,
                    line,
                    expression,
                    static_cast<int>(actual),
                    pcie::statusMessage(actual),
                    static_cast<int>(expected),
                    pcie::statusMessage(expected));
        ++g_failures;
    }
}

#define CHECK_STATUS(expression, expected) checkStatus((expression), (expected), #expression, __LINE__)

void testEcamDecodeAndConfigAccess()
{
    pcie::HostBridgeConfig config;
    config.ecamBase = 0xE0000000ULL;
    config.rootBus = 0;
    pcie::PcieTopology topology(config);
    pcie::Device& device = topology.rootBus().addDevice(3U);
    pcie::Function& endpoint =
        device.addFunction(pcie::HeaderType::Type0, 0x1234U, 0x5678U);
    endpoint.setClassCode(0x02U, 0x00U, 0x00U);

    pcie::U64 address = 0U;
    CHECK_STATUS(topology.encodeEcam(0U, 3U, 0U, 0x10U, address), pcie::Status::Ok);
    CHECK(address == 0xE0018010ULL);

    pcie::EcamAddress decoded;
    CHECK_STATUS(topology.decodeEcam(address, decoded), pcie::Status::Ok);
    CHECK(decoded.bus == 0U);
    CHECK(decoded.device == 3U);
    CHECK(decoded.function == 0U);
    CHECK(decoded.reg == 0x10U);

    CHECK_STATUS(topology.decodeEcam(0xE0000000ULL - 1U, decoded),
                 pcie::Status::AccessOutOfRange);
    CHECK_STATUS(topology.decodeEcam(0xE0000000ULL + pcie::kEcamRegionSize, decoded),
                 pcie::Status::AccessOutOfRange);
    CHECK_STATUS(topology.encodeEcam(0U, 32U, 0U, 0U, address), pcie::Status::InvalidArgument);
    CHECK_STATUS(topology.encodeEcam(0U, 0U, 8U, 0U, address), pcie::Status::InvalidArgument);
    CHECK_STATUS(topology.encodeEcam(0U, 0U, 0U, 0x1000U, address),
                 pcie::Status::InvalidArgument);

    pcie::U32 value = 0U;
    pcie::U64 idAddress = 0U;
    CHECK_STATUS(topology.encodeEcam(0U, 3U, 0U, 0x00U, idAddress), pcie::Status::Ok);
    CHECK_STATUS(topology.readEcam(idAddress, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x56781234U);

    pcie::U64 commandAddress = 0U;
    CHECK_STATUS(topology.encodeEcam(0U, 3U, 0U, 0x04U, commandAddress), pcie::Status::Ok);
    CHECK_STATUS(topology.writeEcam(commandAddress, 2U, 0x0006U), pcie::Status::Ok);
    CHECK_STATUS(topology.readEcam(commandAddress, 2U, value), pcie::Status::Ok);
    CHECK(value == 0x0006U);
    CHECK(endpoint.memorySpaceEnabled());
    CHECK(endpoint.busMasterEnabled());

    CHECK_STATUS(topology.writeEcam(commandAddress, 2U, 0xFFFFU), pcie::Status::Ok);
    CHECK_STATUS(topology.readEcam(commandAddress, 2U, value), pcie::Status::Ok);
    CHECK(value == 0x077FU);

    endpoint.setStatusBits(0xFFFFU);
    pcie::U64 statusAddress = 0U;
    CHECK_STATUS(topology.encodeEcam(0U, 3U, 0U, 0x06U, statusAddress), pcie::Status::Ok);
    CHECK_STATUS(topology.writeEcam(statusAddress, 2U, 0xFFFFU), pcie::Status::Ok);
    CHECK_STATUS(topology.readEcam(statusAddress, 2U, value), pcie::Status::Ok);
    CHECK(value == 0x06FFU);
    CHECK_STATUS(topology.writeEcam(statusAddress, 2U, 0xFFFFU), pcie::Status::Ok);
    CHECK_STATUS(topology.readEcam(statusAddress, 2U, value), pcie::Status::Ok);
    CHECK(value == 0x06FFU);

    CHECK_STATUS(topology.readConfig(0U, 3U, 0U, 0x11U, 2U, value),
                 pcie::Status::MisalignedAccess);
    CHECK_STATUS(topology.writeConfig(0U, 3U, 0U, 0x12U, 4U, 0U),
                 pcie::Status::MisalignedAccess);
    CHECK_STATUS(topology.readConfig(0U, 3U, 0U, 0x10U, 3U, value),
                 pcie::Status::InvalidArgument);
    CHECK_STATUS(topology.readConfig(0U, 4U, 0U, 0x10U, 4U, value),
                 pcie::Status::UnknownBdf);
    CHECK_STATUS(topology.readConfig(0U, 3U, 0U, 0xFFEU, 2U, value), pcie::Status::Ok);
    CHECK_STATUS(topology.readConfig(0U, 3U, 0U, 0xFFCU, 4U, value), pcie::Status::Ok);

    CHECK_STATUS(topology.writeConfig(0U, 3U, 0U, 0x0CU, 1U, 0xABU), pcie::Status::Ok);
    CHECK_STATUS(topology.readConfig(0U, 3U, 0U, 0x0CU, 1U, value), pcie::Status::Ok);
    CHECK(value == 0xABU);

    CHECK_STATUS(topology.writeConfig(0U, 3U, 0U, 0x100U, 4U, 0xDEADBEEFU),
                 pcie::Status::Ok);
    CHECK_STATUS(topology.readConfig(0U, 3U, 0U, 0x100U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0xDEADBEEFU);
    CHECK_STATUS(topology.writeConfig(0U, 3U, 0U, 0x101U, 1U, 0x5AU), pcie::Status::Ok);
    CHECK_STATUS(topology.readConfig(0U, 3U, 0U, 0x100U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0xDEAD5AEFU);
}

void testType0AndType1Layout()
{
    pcie::Function endpoint(pcie::HeaderType::Type0, 0x1111U, 0x2222U);
    CHECK(endpoint.maxBarSlots() == 6U);
    CHECK(endpoint.addBar(0U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);
    CHECK(endpoint.addBar(1U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);
    CHECK(endpoint.addBar(2U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);
    CHECK(endpoint.addBar(3U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);
    CHECK(endpoint.addBar(4U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);
    CHECK(endpoint.addBar(5U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);
    CHECK(endpoint.addBar(pcie::BarKind::Mmio32, 0x1000U, false) ==
          pcie::Status::BarSlotsExhausted);
    CHECK(endpoint.addBar(5U, pcie::BarKind::Mmio64, 0x1000U, false) ==
          pcie::Status::InvalidBarSlot);

    pcie::Function bridge(pcie::HeaderType::Type1, 0x3333U, 0x4444U);
    CHECK(bridge.maxBarSlots() == 2U);
    CHECK(bridge.addBar(0U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);
    CHECK(bridge.addBar(2U, pcie::BarKind::Mmio32, 0x1000U, false) ==
          pcie::Status::InvalidBarSlot);
    CHECK(bridge.addBar(1U, pcie::BarKind::Mmio64, 0x1000U, false) ==
          pcie::Status::InvalidBarSlot);
    CHECK(bridge.addBar(1U, pcie::BarKind::Mmio32, 0x1000U, false) == pcie::Status::Ok);

    CHECK_STATUS(bridge.setBusNumbers(1U, 2U, 3U), pcie::Status::Ok);
    CHECK(bridge.primaryBus() == 1U);
    CHECK(bridge.secondaryBusNumber() == 2U);
    CHECK(bridge.subordinateBus() == 3U);
    CHECK_STATUS(bridge.setBusNumbers(2U, 3U, 2U), pcie::Status::InvalidArgument);

    CHECK_STATUS(bridge.setMemoryWindow(pcie::ResourceRange{0x80000000ULL, 0x80200000ULL}),
                 pcie::Status::Ok);
    const pcie::BridgeWindow memoryWindow = bridge.memoryWindow();
    CHECK(memoryWindow.active);
    CHECK(memoryWindow.base == 0x80000000ULL);
    CHECK(memoryWindow.limit == 0x801FFFFFULL);

    CHECK_STATUS(bridge.setPrefetchWindow(pcie::ResourceRange{0x100000000ULL, 0x100200000ULL}),
                 pcie::Status::Ok);
    const pcie::BridgeWindow prefetchWindow = bridge.prefetchWindow();
    CHECK(prefetchWindow.active);
    CHECK(prefetchWindow.base == 0x100000000ULL);
    CHECK(prefetchWindow.limit == 0x1001FFFFFULL);

    CHECK_STATUS(bridge.setIoWindow(pcie::ResourceRange{0x2000ULL, 0x3000ULL}),
                 pcie::Status::Ok);
    const pcie::BridgeWindow ioWindow = bridge.ioWindow();
    CHECK(ioWindow.active);
    CHECK(ioWindow.base == 0x2000ULL);
    CHECK(ioWindow.limit == 0x2FFFU);

    CHECK_STATUS(bridge.setMemoryWindow(pcie::ResourceRange{0x80000001ULL, 0x80200000ULL}),
                 pcie::Status::InvalidArgument);
    CHECK_STATUS(endpoint.setMemoryWindow(pcie::ResourceRange{0x80000000ULL, 0x80200000ULL}),
                 pcie::Status::NotBridge);
}

void testBarProbeProtocol()
{
    pcie::Function endpoint(pcie::HeaderType::Type0, 0x1234U, 0x5678U);
    CHECK_STATUS(endpoint.addBar(0U, pcie::BarKind::Mmio32, 0x10000U, false),
                 pcie::Status::Ok);
    CHECK_STATUS(endpoint.addBar(2U, pcie::BarKind::Mmio64, 0x4000U, true),
                 pcie::Status::Ok);

    pcie::U32 value = 0U;
    CHECK_STATUS(endpoint.read(0x10U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0U);
    CHECK_STATUS(endpoint.write(0x10U, 4U, 0xFFFFFFFFU), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x10U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0xFFFF0000U);
    CHECK_STATUS(endpoint.read(0x14U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0U);

    CHECK_STATUS(endpoint.write(0x10U, 4U, 0x80010000U), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x10U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x80010000U);
    CHECK_STATUS(endpoint.write(0x10U, 4U, 0x80011234U), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x10U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x80010000U);

    CHECK_STATUS(endpoint.read(0x18U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x0000000CU);
    CHECK_STATUS(endpoint.read(0x1CU, 4U, value), pcie::Status::Ok);
    CHECK(value == 0U);

    CHECK_STATUS(endpoint.write(0x1CU, 4U, 0x00000001U), pcie::Status::Ok);
    CHECK_STATUS(endpoint.write(0x18U, 4U, 0xFFFFFFFFU), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x18U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0xFFFFC00CU);
    CHECK_STATUS(endpoint.read(0x1CU, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x00000001U);

    CHECK_STATUS(endpoint.write(0x1CU, 4U, 0xFFFFFFFFU), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x18U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0xFFFFC00CU);
    CHECK_STATUS(endpoint.read(0x1CU, 4U, value), pcie::Status::Ok);
    CHECK(value == 0xFFFFFFFFU);

    CHECK_STATUS(endpoint.write(0x18U, 4U, 0x00000000U), pcie::Status::Ok);
    CHECK_STATUS(endpoint.write(0x1CU, 4U, 0x00000001U), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x18U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x0000000CU);
    CHECK_STATUS(endpoint.read(0x1CU, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x00000001U);

    CHECK_STATUS(endpoint.write(0x18U, 4U, 0xFFFFFFFFU), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x1CU, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x00000001U);
    CHECK_STATUS(endpoint.write(0x18U, 4U, 0x00005234U), pcie::Status::Ok);
    CHECK_STATUS(endpoint.read(0x18U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x0000400CU);

    pcie::Function ioEndpoint(pcie::HeaderType::Type0, 0x9999U, 0x8888U);
    CHECK_STATUS(ioEndpoint.addBar(0U, pcie::BarKind::Io, 0x100U, false), pcie::Status::Ok);
    CHECK_STATUS(ioEndpoint.write(0x10U, 4U, 0xFFFFFFFFU), pcie::Status::Ok);
    CHECK_STATUS(ioEndpoint.read(0x10U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0xFFFFFF01U);

    CHECK_STATUS(endpoint.setBarAddress(2U, 0x100000001ULL), pcie::Status::MisalignedAccess);
    CHECK_STATUS(endpoint.setBarAddress(1U, 0x1000U), pcie::Status::InvalidBarSlot);
}

void testBusNumbering()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x90000000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x110000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Bus& root = topology.rootBus();

    pcie::Function& bridge1 =
        root.addDevice(1U).addFunction(pcie::HeaderType::Type1, 0x1000U, 0x0001U);
    pcie::Bus& bus1 = bridge1.createSecondaryBus();
    pcie::Function& bridge2 =
        bus1.addDevice(2U).addFunction(pcie::HeaderType::Type1, 0x2000U, 0x0002U);
    pcie::Bus& bus2 = bridge2.createSecondaryBus();
    pcie::Function& endpoint =
        bus2.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x3000U, 0x0003U);
    endpoint.addBar(pcie::BarKind::Mmio32, 0x1000U, false);

    pcie::Function& bridge3 =
        root.addDevice(3U).addFunction(pcie::HeaderType::Type1, 0x4000U, 0x0004U);
    bridge3.createSecondaryBus();

    pcie::Device& multifunctionDevice = root.addDevice(4U);
    pcie::Function& function1 =
        multifunctionDevice.addFunction(1U, pcie::HeaderType::Type0, 0x5000U, 0x0005U);
    pcie::Function& function0 =
        multifunctionDevice.addFunction(0U, pcie::HeaderType::Type0, 0x6000U, 0x0006U);

    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);

    CHECK(bridge1.primaryBus() == 0U);
    CHECK(bridge1.secondaryBusNumber() == 1U);
    CHECK(bridge1.subordinateBus() == 2U);
    CHECK(bridge2.primaryBus() == 1U);
    CHECK(bridge2.secondaryBusNumber() == 2U);
    CHECK(bridge2.subordinateBus() == 2U);
    CHECK(bridge3.primaryBus() == 0U);
    CHECK(bridge3.secondaryBusNumber() == 3U);
    CHECK(bridge3.subordinateBus() == 3U);

    CHECK(topology.findFunction(2U, 0U, 0U) == &endpoint);
    CHECK(topology.findFunction(1U, 2U, 0U) == &bridge2);
    CHECK(topology.findBus(3U) == bridge3.secondaryBus());
    CHECK(topology.findFunction(0U, 4U, 0U) == &function0);
    CHECK(topology.findFunction(0U, 4U, 1U) == &function1);
    CHECK(function0.isMultifunction());
    CHECK(function1.isMultifunction());
    CHECK(endpoint.isMultifunction() == false);
}

void testNestedAllocation()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0xB0000000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x2000000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Bus& root = topology.rootBus();

    pcie::Function& bridge1 =
        root.addDevice(1U).addFunction(pcie::HeaderType::Type1, 0x1000U, 0x0001U);
    pcie::Bus& bus1 = bridge1.createSecondaryBus();
    pcie::Function& bridge2 =
        bus1.addDevice(2U).addFunction(pcie::HeaderType::Type1, 0x2000U, 0x0002U);
    pcie::Bus& bus2 = bridge2.createSecondaryBus();
    pcie::Function& endpoint =
        bus2.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x3000U, 0x0003U);
    CHECK_STATUS(endpoint.addBar(pcie::BarKind::Mmio32, 0x200000U, false), pcie::Status::Ok);
    CHECK_STATUS(endpoint.addBar(pcie::BarKind::Mmio64, 0x80000000ULL, true),
                 pcie::Status::Ok);

    pcie::Function& rootEndpoint =
        root.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x4000U, 0x0004U);
    CHECK_STATUS(rootEndpoint.addBar(pcie::BarKind::Mmio32, 0x100000U, false),
                 pcie::Status::Ok);

    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);
    const std::vector<pcie::BarInfo> endpointBars = endpoint.bars();
    const std::vector<pcie::BarInfo> rootBars = rootEndpoint.bars();
    CHECK(endpointBars.size() == 2U);
    CHECK(rootBars.size() == 1U);
    for (const pcie::BarInfo& bar : endpointBars) {
        CHECK((bar.address % bar.size) == 0U);
    }
    for (const pcie::BarInfo& bar : rootBars) {
        CHECK((bar.address % bar.size) == 0U);
    }

    const pcie::BridgeWindow bridge1Memory = bridge1.memoryWindow();
    const pcie::BridgeWindow bridge1Prefetch = bridge1.prefetchWindow();
    const pcie::BridgeWindow bridge2Memory = bridge2.memoryWindow();
    const pcie::BridgeWindow bridge2Prefetch = bridge2.prefetchWindow();
    CHECK(bridge1Memory.active);
    CHECK(bridge1Prefetch.active);
    CHECK(bridge2Memory.active);
    CHECK(bridge2Prefetch.active);
    CHECK((bridge1Memory.base % pcie::kBridgeWindowGranularity) == 0U);
    CHECK(((bridge1Memory.limit + 1U) % pcie::kBridgeWindowGranularity) == 0U);
    CHECK((bridge2Memory.base % pcie::kBridgeWindowGranularity) == 0U);
    CHECK(((bridge2Memory.limit + 1U) % pcie::kBridgeWindowGranularity) == 0U);
    CHECK((bridge1Prefetch.base % pcie::kBridgeWindowGranularity) == 0U);
    CHECK((bridge2Prefetch.base % pcie::kBridgeWindowGranularity) == 0U);

    CHECK(bridge2Memory.contains(endpointBars[0].address));
    CHECK(bridge1Memory.contains(endpointBars[0].address));
    CHECK(bridge2Prefetch.contains(endpointBars[1].address));
    CHECK(bridge1Prefetch.contains(endpointBars[1].address));
    CHECK(endpointBars[0].address + endpointBars[0].size <= pcie::kFourGiB);
    CHECK(rootEndpoint.bars()[0].address >= bridge1Memory.limit + 1U);
    CHECK(bridge1.secondaryBusNumber() == 1U);
    CHECK(bridge1.subordinateBus() == 2U);

    CHECK_STATUS(topology.validateRouting(), pcie::Status::Ok);
    topology.setMemorySpaceEnabled(true);
    const pcie::RouteResult memoryRoute = topology.route(endpointBars[0].address + 0x1234U);
    CHECK(memoryRoute.status == pcie::Status::Ok);
    CHECK(memoryRoute.target == &endpoint);
    CHECK(memoryRoute.barSlot == 0U);
    CHECK(memoryRoute.offset == 0x1234U);
    const pcie::RouteResult prefetchRoute = topology.route(endpointBars[1].address + 0x1000U);
    CHECK(prefetchRoute.status == pcie::Status::Ok);
    CHECK(prefetchRoute.target == &endpoint);
    CHECK(prefetchRoute.barSlot == 1U);
    CHECK(prefetchRoute.offset == 0x1000U);
}

void testLargeBarFirst()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x90000000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x110000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Bus& root = topology.rootBus();

    pcie::Function& large =
        root.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x1000U, 0x0001U);
    pcie::Function& small =
        root.addDevice(1U).addFunction(pcie::HeaderType::Type0, 0x2000U, 0x0002U);
    CHECK_STATUS(large.addBar(pcie::BarKind::Mmio32, 0x1000000U, false), pcie::Status::Ok);
    CHECK_STATUS(small.addBar(pcie::BarKind::Mmio32, 0x100000U, false), pcie::Status::Ok);

    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);
    const pcie::BarInfo largeBar = large.bars()[0];
    const pcie::BarInfo smallBar = small.bars()[0];
    CHECK(largeBar.address == 0x80000000ULL);
    CHECK(smallBar.address == 0x81000000ULL);
    CHECK((largeBar.address % largeBar.size) == 0U);
    CHECK((smallBar.address % smallBar.size) == 0U);
}

void testDefaultHostWindows()
{
    pcie::PcieTopology topology;
    pcie::Function& endpoint =
        topology.rootBus().addDevice(0U).addFunction(
            pcie::HeaderType::Type0, 0x1000U, 0x0001U);
    CHECK_STATUS(endpoint.addBar(pcie::BarKind::Mmio64, 0x80000000ULL, true),
                 pcie::Status::Ok);
    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);
    const pcie::BarInfo bar = endpoint.bars()[0];
    CHECK(bar.address == pcie::kFourGiB);
    CHECK((bar.address >> 32U) == 1U);
    CHECK_STATUS(topology.validateRouting(), pcie::Status::Ok);
    topology.setMemorySpaceEnabled(true);
    const pcie::RouteResult route = topology.route(bar.address + 0x10U);
    CHECK(route.status == pcie::Status::Ok);
    CHECK(route.target == &endpoint);
    CHECK(route.offset == 0x10U);
}

void test64BitBarAbove4GiB()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0xB0000000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x2000000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Bus& root = topology.rootBus();

    pcie::Function& bridge =
        root.addDevice(0U).addFunction(pcie::HeaderType::Type1, 0x1000U, 0x0001U);
    pcie::Bus& childBus = bridge.createSecondaryBus();
    pcie::Function& endpoint =
        childBus.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x2000U, 0x0002U);
    CHECK_STATUS(endpoint.addBar(pcie::BarKind::Mmio64, 0x80000000ULL, true),
                 pcie::Status::Ok);
    CHECK_STATUS(endpoint.addBar(pcie::BarKind::Mmio32, 0x20000000U, false),
                 pcie::Status::Ok);

    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);
    const pcie::BarInfo prefetchBar = endpoint.bars()[0];
    const pcie::BarInfo memoryBar = endpoint.bars()[1];
    CHECK(prefetchBar.address >= pcie::kFourGiB);
    CHECK((prefetchBar.address & 0xFFFFFFFFULL) == 0U);
    CHECK((prefetchBar.address >> 32U) == 1U);
    CHECK(memoryBar.address + memoryBar.size <= pcie::kFourGiB);
    CHECK(bridge.prefetchWindow().contains(prefetchBar.address));
    CHECK(bridge.memoryWindow().contains(memoryBar.address));

    pcie::U32 value = 0U;
    CHECK_STATUS(endpoint.read(0x10U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x0000000CU);
    CHECK_STATUS(endpoint.read(0x14U, 4U, value), pcie::Status::Ok);
    CHECK(value == 0x00000001U);

    topology.setMemorySpaceEnabled(true);
    const pcie::RouteResult route = topology.route(prefetchBar.address + 0x1000U);
    CHECK(route.status == pcie::Status::Ok);
    CHECK(route.target == &endpoint);
    CHECK(route.offset == 0x1000U);
}

void testResourceExhaustionLeavesStateUnchanged()
{
    {
        pcie::HostBridgeConfig config;
        config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x80100000ULL};
        config.prefetch = pcie::ResourceRange{};
        pcie::PcieTopology topology(config);
        pcie::Function& bridge =
            topology.rootBus().addDevice(0U).addFunction(
                pcie::HeaderType::Type1, 0x1000U, 0x0001U);
        pcie::Bus& childBus = bridge.createSecondaryBus();
        pcie::Function& endpoint =
            childBus.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x2000U, 0x0002U);
        endpoint.addBar(pcie::BarKind::Mmio32, 0x200000U, false);
        CHECK_STATUS(topology.enumerate(), pcie::Status::ResourceExhaustedMmio32);
        CHECK(endpoint.bars()[0].address == 0U);
        CHECK(bridge.primaryBus() == 0U);
        CHECK(bridge.secondaryBusNumber() == 0U);
        CHECK(bridge.subordinateBus() == 0U);
        CHECK(bridge.memoryWindow().active == false);
    }
    {
        pcie::HostBridgeConfig config;
        config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x90000000ULL};
        config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x180000000ULL};
        pcie::PcieTopology topology(config);
        pcie::Function& endpoint =
            topology.rootBus().addDevice(0U).addFunction(
                pcie::HeaderType::Type0, 0x1000U, 0x0001U);
        endpoint.addBar(pcie::BarKind::Mmio64, 0x100000000ULL, true);
        CHECK_STATUS(topology.enumerate(), pcie::Status::ResourceExhaustedPrefetch);
        CHECK(endpoint.bars()[0].address == 0U);
    }
    {
        pcie::HostBridgeConfig config;
        config.rootBus = 255U;
        config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x90000000ULL};
        config.prefetch = pcie::ResourceRange{};
        pcie::PcieTopology topology(config);
        pcie::Function& bridge =
            topology.rootBus().addDevice(0U).addFunction(
                pcie::HeaderType::Type1, 0x1000U, 0x0001U);
        bridge.createSecondaryBus();
        CHECK_STATUS(topology.enumerate(), pcie::Status::BusNumberExhausted);
        CHECK(bridge.primaryBus() == 0U);
        CHECK(bridge.secondaryBusNumber() == 0U);
        CHECK(bridge.subordinateBus() == 0U);
    }
    {
        pcie::HostBridgeConfig config;
        config.mmio32 = pcie::ResourceRange{0x80000000ULL, pcie::kFourGiB + 1U};
        pcie::PcieTopology topology(config);
        pcie::Function& endpoint =
            topology.rootBus().addDevice(0U).addFunction(
                pcie::HeaderType::Type0, 0x1000U, 0x0001U);
        endpoint.addBar(pcie::BarKind::Mmio32, 0x1000U, false);
        CHECK_STATUS(topology.enumerate(), pcie::Status::HostWindowOverflow32);
        CHECK(endpoint.bars()[0].address == 0U);
    }
}

void testMseRoutingAndBlackHole()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0xB0000000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x2000000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Bus& root = topology.rootBus();
    pcie::Function& bridge1 =
        root.addDevice(1U).addFunction(pcie::HeaderType::Type1, 0x1000U, 0x0001U);
    pcie::Bus& bus1 = bridge1.createSecondaryBus();
    pcie::Function& bridge2 =
        bus1.addDevice(2U).addFunction(pcie::HeaderType::Type1, 0x2000U, 0x0002U);
    pcie::Bus& bus2 = bridge2.createSecondaryBus();
    pcie::Function& endpoint =
        bus2.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x3000U, 0x0003U);
    endpoint.addBar(pcie::BarKind::Mmio32, 0x200000U, false);

    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);
    const pcie::U64 targetAddress = endpoint.bars()[0].address + 0x100U;

    CHECK(topology.route(targetAddress).status == pcie::Status::RouteBlocked);
    topology.setMemorySpaceEnabled(true);
    pcie::RouteResult route = topology.route(targetAddress);
    CHECK(route.status == pcie::Status::Ok);
    CHECK(route.target == &endpoint);
    CHECK(route.offset == 0x100U);

    bridge2.clearCommandBits(pcie::kCommandMemoryEnable);
    route = topology.route(targetAddress);
    CHECK(route.status == pcie::Status::RouteBlocked);
    CHECK(route.blockedAt == &bridge2);

    pcie::RoutingTable table;
    CHECK_STATUS(topology.buildRoutingTable(table), pcie::Status::Ok);
    CHECK(table.entries().size() == 1U);
    CHECK(table.entries()[0].active == false);
    pcie::RouteResult tableRoute = table.lookup(targetAddress);
    CHECK(tableRoute.status == pcie::Status::RouteBlocked);
    CHECK(tableRoute.target == &endpoint);
    CHECK(tableRoute.blockedAt == &bridge2);

    bridge2.setCommandBits(pcie::kCommandMemoryEnable);
    CHECK_STATUS(topology.buildRoutingTable(table), pcie::Status::Ok);
    tableRoute = table.lookup(targetAddress);
    CHECK(tableRoute.status == pcie::Status::Ok);
    CHECK(tableRoute.target == &endpoint);
    CHECK(tableRoute.offset == 0x100U);

    bridge1.clearCommandBits(pcie::kCommandMemoryEnable);
    route = topology.route(targetAddress);
    CHECK(route.status == pcie::Status::RouteBlocked);
    CHECK(route.blockedAt == &bridge1);
    bridge1.setCommandBits(pcie::kCommandMemoryEnable);

    endpoint.clearCommandBits(pcie::kCommandMemoryEnable);
    route = topology.route(targetAddress);
    CHECK(route.status == pcie::Status::RouteBlocked);
    CHECK(route.blockedAt == &endpoint);
    endpoint.setCommandBits(pcie::kCommandMemoryEnable);

    const pcie::BridgeWindow originalMemory = bridge2.memoryWindow();
    const pcie::BridgeWindow originalParentMemory = bridge1.memoryWindow();
    CHECK_STATUS(bridge2.setMemoryWindow(
                     pcie::ResourceRange{originalMemory.base, originalMemory.base + 0x400000ULL}),
                 pcie::Status::Ok);
    CHECK_STATUS(bridge1.setMemoryWindow(
                     pcie::ResourceRange{originalParentMemory.base,
                                         originalParentMemory.base + 0x400000ULL}),
                 pcie::Status::Ok);
    const pcie::U64 holeAddress = originalMemory.base + 0x300000ULL;
    route = topology.route(holeAddress);
    CHECK(route.status == pcie::Status::RouteBlackHole);
    CHECK(route.blockedAt == &bridge2);

    CHECK(topology.route(0x40000000ULL).status == pcie::Status::RouteNotFound);
}

void testOverlapRejection()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x80200000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x100200000ULL};
    pcie::PcieTopology topology(config);
    pcie::Bus& root = topology.rootBus();
    pcie::Function& first =
        root.addDevice(0U).addFunction(pcie::HeaderType::Type0, 0x1000U, 0x0001U);
    pcie::Function& second =
        root.addDevice(1U).addFunction(pcie::HeaderType::Type0, 0x2000U, 0x0002U);
    first.addBar(pcie::BarKind::Mmio32, 0x1000U, false);
    second.addBar(pcie::BarKind::Mmio32, 0x1000U, false);
    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);
    topology.setMemorySpaceEnabled(true);
    const pcie::U64 firstAddress = first.bars()[0].address;
    CHECK(firstAddress != second.bars()[0].address);

    CHECK_STATUS(second.setBarAddress(0U, firstAddress), pcie::Status::Ok);
    CHECK_STATUS(topology.validateRouting(), pcie::Status::RouteOverlap);
    CHECK(topology.route(firstAddress + 0x10U).status == pcie::Status::RouteOverlap);
    pcie::RoutingTable table;
    CHECK_STATUS(topology.buildRoutingTable(table), pcie::Status::RouteOverlap);

    pcie::RoutingTable directTable;
    CHECK_STATUS(directTable.add(0x1000U, 0x1000U, &first, 0U, true, {}), pcie::Status::Ok);
    CHECK_STATUS(directTable.add(0x1800U, 0x1000U, &second, 0U, true, {}),
                 pcie::Status::RouteOverlap);

    CHECK_STATUS(second.setBarAddress(0U, second.bars()[0].address + 0x1000U),
                 pcie::Status::Ok);
    CHECK_STATUS(topology.validateRouting(), pcie::Status::Ok);
}

void testSiblingBridgeWindowOverlap()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x90000000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x110000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Bus& root = topology.rootBus();
    pcie::Function& bridge1 =
        root.addDevice(0U).addFunction(pcie::HeaderType::Type1, 0x1000U, 0x0001U);
    pcie::Function& bridge2 =
        root.addDevice(1U).addFunction(pcie::HeaderType::Type1, 0x2000U, 0x0002U);
    bridge1.createSecondaryBus();
    bridge2.createSecondaryBus();
    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);

    CHECK_STATUS(bridge1.setMemoryWindow(
                     pcie::ResourceRange{0x80000000ULL, 0x80200000ULL}),
                 pcie::Status::Ok);
    CHECK_STATUS(bridge2.setMemoryWindow(
                     pcie::ResourceRange{0x80000000ULL, 0x80200000ULL}),
                 pcie::Status::Ok);
    CHECK_STATUS(topology.validateRouting(), pcie::Status::RouteOverlap);
    CHECK(topology.route(0x80001000ULL).status == pcie::Status::RouteOverlap);
}

void testHostWindowIsolation()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x90000000ULL};
    config.prefetch = pcie::ResourceRange{0x88000000ULL, 0x98000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Function& endpoint =
        topology.rootBus().addDevice(0U).addFunction(
            pcie::HeaderType::Type0, 0x1000U, 0x0001U);
    endpoint.addBar(pcie::BarKind::Mmio32, 0x1000U, false);
    CHECK_STATUS(topology.enumerate(), pcie::Status::InvalidHostWindow);
    CHECK(endpoint.bars()[0].address == 0U);
}

void testReenumerationClearsStaleWindows()
{
    pcie::HostBridgeConfig config;
    config.mmio32 = pcie::ResourceRange{0x80000000ULL, 0x90000000ULL};
    config.prefetch = pcie::ResourceRange{0x100000000ULL, 0x110000000ULL};
    pcie::PcieTopology topology(config);
    pcie::Function& bridge =
        topology.rootBus().addDevice(0U).addFunction(
            pcie::HeaderType::Type1, 0x1000U, 0x0001U);
    bridge.createSecondaryBus();

    CHECK_STATUS(topology.enumerate(), pcie::Status::Ok);
    CHECK(bridge.memoryWindow().active == false);
    CHECK_STATUS(bridge.setMemoryWindow(
                     pcie::ResourceRange{0x80000000ULL, 0x80200000ULL}),
                 pcie::Status::Ok);
    CHECK(bridge.memoryWindow().active);
    CHECK_STATUS(topology.allocateResources(), pcie::Status::Ok);
    CHECK(bridge.memoryWindow().active == false);
}

void testLibraryVersion()
{
    CHECK(pcie::libraryVersion() != nullptr);
}

}

int main()
{
    testEcamDecodeAndConfigAccess();
    testType0AndType1Layout();
    testBarProbeProtocol();
    testBusNumbering();
    testNestedAllocation();
    testLargeBarFirst();
    testDefaultHostWindows();
    test64BitBarAbove4GiB();
    testResourceExhaustionLeavesStateUnchanged();
    testMseRoutingAndBlackHole();
    testOverlapRejection();
    testSiblingBridgeWindowOverlap();
    testHostWindowIsolation();
    testReenumerationClearsStaleWindows();
    testLibraryVersion();

    if (g_failures != 0) {
        std::printf("%d test assertion(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all pcie_ecam tests passed\n");
    return 0;
}
