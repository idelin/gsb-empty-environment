#include "TestLite.hpp"
#include "TestFixtures.hpp"

using namespace vsafe;
using namespace vsafe_test;

TEST_CASE("gpa_map: regions grant read/write permissions and containment") {
    GpaMemoryMap map;
    TL_CHECK(map.addRegion(0x1000, 0x1000, GpaAccess::Read));
    TL_CHECK(map.addRegion(0x2000, 0x1000, GpaAccess::ReadWrite));

    TL_CHECK(map.contains(0x1000, 16, false));
    TL_CHECK(map.contains(0x1FF0, 0x10, false));      // ends exactly at 0x2000
    TL_CHECK(!map.contains(0x1FF0, 0x20, false));      // crosses region end
    TL_CHECK(!map.contains(0x1000, 16, true));         // read-only region
    TL_CHECK(map.contains(0x2000, 32, true));        // RW region
    TL_CHECK(map.contains(0x2FF0, 0x10, true));
    TL_CHECK(!map.contains(0x3000, 1, false));        // outside
    TL_CHECK(map.findRegion(0x2100, 8, true) != nullptr);
    TL_CHECK(map.findRegion(0x1100, 8, true) == nullptr);
}

TEST_CASE("gpa_map: rejects overlapping and overflowing regions") {
    GpaMemoryMap map;
    TL_CHECK(map.addRegion(0x1000, 0x1000, GpaAccess::ReadWrite));
    TL_CHECK(!map.addRegion(0x1800, 0x1000, GpaAccess::ReadWrite)); // overlap
    TL_CHECK(!map.addRegion(0x0F00, 0x200, GpaAccess::ReadWrite));  // overlap
    TL_CHECK(map.addRegion(0x3000, 0x100, GpaAccess::Read));         // adjacent ok
    TL_CHECK(!map.addRegion(UINT64_MAX - 10, 100, GpaAccess::Read)); // wrap
    TL_CHECK(!map.addRegion(0, 0, GpaAccess::Read));                 // empty
    TL_CHECK_EQ(map.regions().size(), static_cast<size_t>(2));
}

TEST_CASE("gpa_map: addNoOverflow catches addr+len wrap") {
    uint64_t end = 0;
    TL_CHECK(GpaMemoryMap::addNoOverflow(0x1000, 0x100, end));
    TL_CHECK_EQ(end, 0x1100ull);
    TL_CHECK(!GpaMemoryMap::addNoOverflow(UINT64_MAX - 5, 10, end));
    TL_CHECK(!GpaMemoryMap::addNoOverflow(UINT64_MAX, 1, end));
}

TEST_CASE("gpa_map: read callback routing and fault propagation") {
    FakeGuest guest;
    guest.addRam(0x10000, 0x1000, GpaAccess::ReadWrite);
    guest.put32(0x10000 + 4, 0xDEADBEEFu);

    uint32_t value = 0;
    TL_CHECK(guest.map.readLe32(0x10004, value));
    TL_CHECK_EQ(value, 0xDEADBEEFu);

    guest.globalReadFault = true;
    TL_CHECK(!guest.map.readLe32(0x10004, value));
    guest.globalReadFault = false;

    // Callback that rejects a specific GPA window (simulated device fault).
    guest.readFaultHook = [](uint64_t gpa, uint64_t) {
        return gpa >= 0x10100 && gpa < 0x10200;
    };
    TL_CHECK(guest.map.readLe32(0x10004, value));
    TL_CHECK(!guest.map.readLe32(0x10100, value));

    GpaMemoryMap noCallback;
    uint8_t buf[4] = {};
    TL_CHECK(!noCallback.read(0x0, buf, sizeof(buf)));
}

TEST_CASE("gpa_map: zero-length range at region boundary is contained") {
    GpaMemoryMap map;
    map.addRegion(0x4000, 0x100, GpaAccess::ReadWrite);
    TL_CHECK(map.contains(0x4100, 0, true));
    TL_CHECK(map.contains(0x4000, 0, false));
}
