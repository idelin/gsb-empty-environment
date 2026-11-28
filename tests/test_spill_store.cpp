#include "test_util.h"

#include "vagg/spill_store.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> makeRecord(std::size_t index) {
  std::vector<std::uint8_t> record;
  record.push_back(0);
  record.push_back(static_cast<std::uint8_t>(index & 0xffU));
  record.push_back(0xff);
  for (std::size_t byte = 0; byte < index % 37; ++byte) {
    record.push_back(static_cast<std::uint8_t>((index + byte) & 0xffU));
  }
  return record;
}

void exercise(vagg::SpillStore& store, int rounds) {
  const std::uint32_t first = store.createPartition();
  const std::uint32_t second = store.createPartition();
  std::vector<std::vector<std::uint8_t>> expected_first;
  std::vector<std::vector<std::uint8_t>> expected_second;

  for (int round = 0; round < rounds; ++round) {
    const auto record = makeRecord(static_cast<std::size_t>(round));
    store.appendRecord(first, record.data(), record.size());
    expected_first.push_back(record);
    if ((round % 3) == 0) {
      const auto other = makeRecord(static_cast<std::size_t>(round + 100));
      store.appendRecord(second, other.data(), other.size());
      expected_second.push_back(other);
    }
  }
  CHECK(store.recordCount(first) == expected_first.size());
  CHECK(store.recordCount(second) == expected_second.size());
  CHECK(store.partitionCount() >= 2);
  CHECK(store.bytesWritten() > 0);

  auto check_reader = [](std::unique_ptr<vagg::SpillReader> reader,
                         const std::vector<std::vector<std::uint8_t>>& expected) {
    std::size_t index = 0;
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    while (reader->next(&data, &size)) {
      CHECK(index < expected.size());
      CHECK(size == expected[index].size());
      if (size != 0) {
        CHECK(std::memcmp(data, expected[index].data(), size) == 0);
      }
      ++index;
    }
    CHECK(index == expected.size());
  };

  check_reader(store.openPartition(first), expected_first);
  check_reader(store.openPartition(second), expected_second);

  const std::uint32_t empty = store.createPartition();
  auto empty_reader = store.openPartition(empty);
  const std::uint8_t* data = nullptr;
  std::size_t size = 1;
  CHECK(!empty_reader->next(&data, &size));

  store.dropPartition(second);
  CHECK(store.recordCount(second) == 0);
}

}  // namespace

int main() {
  try {
    vagg::MemorySpillStore memory_store;
    exercise(memory_store, 50);

    std::string directory;
    {
      vagg::FileSpillStore file_store;
      directory = file_store.directory();
      CHECK(std::filesystem::exists(directory));
      exercise(file_store, 50);
    }
    CHECK(!std::filesystem::exists(directory));

    std::cout << "test_spill_store passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_spill_store failed: " << error.what() << '\n';
    return 1;
  }
}
