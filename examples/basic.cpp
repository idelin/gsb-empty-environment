#include <cstdint>
#include <iostream>
#include <string>

#include "wiscdb/wiscdb.h"

int main(int argc, char** argv) {
  const std::string directory =
      argc > 1 ? std::string(argv[1]) : std::string("wiscdb-example-data");

  wiscdb::StoreOptions options;
  options.inline_threshold = 64U;
  options.segment_bytes = 256U * 1024U;
  options.gc_min_dirty_percent = 30U;

  wiscdb::KVStore store(directory, options);
  wiscdb::Status status = store.Open();
  if (!status.ok()) {
    std::cerr << "open failed: " << status.ToString() << '\n';
    return 1;
  }

  status = store.Put("inline", "small value");
  if (!status.ok()) {
    std::cerr << "put failed: " << status.ToString() << '\n';
    return 1;
  }
  status = store.Put("large", std::string(4096U, 'V'));
  if (!status.ok()) {
    std::cerr << "put failed: " << status.ToString() << '\n';
    return 1;
  }

  const auto snapshot = store.CreateSnapshot();
  (void)store.Put("large", std::string(4096U, 'W'));

  std::string value;
  status = snapshot->Get("large", &value);
  if (!status.ok()) {
    std::cerr << "snapshot read failed: " << status.ToString() << '\n';
    return 1;
  }
  std::cout << "snapshot value size: " << value.size() << '\n';

  const wiscdb::GCStats gc = store.RunGC(false);
  std::cout << "sealed segments removed: " << gc.segments_removed
            << ", bytes reclaimed: " << gc.bytes_reclaimed << '\n';
  std::cout << "value-log bytes: " << store.ValueLogBytes() << '\n';
  return 0;
}
