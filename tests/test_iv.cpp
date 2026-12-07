#include <set>
#include <vector>

#include "tetra_aie/iv.hpp"

#include "test_util.hpp"

int main() {
  using tetra::Direction;
  using tetra::SlotAddress;

  // Determinism: the same slot address always yields the same IV.
  const SlotAddress base{7, 3, 2, 1, Direction::Uplink};
  CHECK(tetra::deriveSlotIv(base) == tetra::deriveSlotIv(base));

  // Every address component must influence the IV.
  SlotAddress other = base;
  other.hn ^= 0x0001;
  CHECK(tetra::deriveSlotIv(other) != tetra::deriveSlotIv(base));
  other = base;
  other.mn ^= 0x01;
  CHECK(tetra::deriveSlotIv(other) != tetra::deriveSlotIv(base));
  other = base;
  other.fn ^= 0x01;
  CHECK(tetra::deriveSlotIv(other) != tetra::deriveSlotIv(base));
  other = base;
  other.sn ^= 0x01;
  CHECK(tetra::deriveSlotIv(other) != tetra::deriveSlotIv(base));
  other = base;
  other.dir = Direction::Downlink;
  CHECK(tetra::deriveSlotIv(other) != tetra::deriveSlotIv(base));

  // Uniqueness sweep across a window of the frame structure, both
  // directions included: no two slots may share an IV.
  std::set<std::vector<std::uint8_t>> seen;
  std::size_t count = 0;
  for (std::uint16_t hn = 0; hn < 4; ++hn) {
    for (std::uint8_t mn = 0; mn < 18; ++mn) {
      for (std::uint8_t fn = 0; fn < 4; ++fn) {
        for (std::uint8_t sn = 0; sn < 4; ++sn) {
          for (const Direction dir :
               {Direction::Uplink, Direction::Downlink}) {
            const auto iv =
                tetra::deriveSlotIv(SlotAddress{hn, mn, fn, sn, dir});
            seen.insert(std::vector<std::uint8_t>(iv.begin(), iv.end()));
            ++count;
          }
        }
      }
    }
  }
  CHECK(seen.size() == count);

  return testutil::summary("iv");
}
