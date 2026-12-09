#include "mseed_gen.hpp"

#include <cstdio>
#include <string>

using namespace mseed_test;

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "sample.mseed";
  FILE* file = std::fopen(path, "wb");
  if (file == nullptr) {
    std::fprintf(stderr, "cannot write %s\n", path);
    return 2;
  }

  RecordSpec steim_spec;
  steim_spec.length = 1024;
  steim_spec.encoding = 7;
  steim_spec.little = false;
  steim_spec.station = "DEMO";
  steim_spec.network = "XX";
  const SteimRecord steim = build_steim_record(steim_spec, 80);
  std::fwrite(steim.bytes.data(), 1, steim.bytes.size(), file);

  RecordSpec int_spec;
  int_spec.length = 256;
  int_spec.encoding = 1;
  int_spec.little = true;
  int_spec.station = "DEMO";
  int_spec.network = "XX";
  int_spec.intSamples.resize(64);
  for (std::size_t i = 0; i < int_spec.intSamples.size(); ++i) {
    int_spec.intSamples[i] = static_cast<std::int32_t>(i * 17 - 512);
  }
  const Bytes fixed = build_fixed_record(int_spec);
  std::fwrite(fixed.data(), 1, fixed.size(), file);

  std::fclose(file);
  std::printf("wrote %zu bytes to %s\n", steim.bytes.size() + fixed.size(), path);
  return 0;
}
