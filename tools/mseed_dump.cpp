#include "miniseed/decoder.hpp"

#include <cstdlib>
#include <cstdio>
#include <cstring>

namespace {

using namespace mseed;

class PrintingSink final : public EventSink {
public:
  explicit PrintingSink(bool show_values) noexcept : show_values_(show_values) {}

  void onRecord(const RecordInfo& record) noexcept override {
    std::printf(
        "RECORD offset=%llu index=%u seq=%.6s quality=%c network=%s station=%s "
        "location=%s channel=%s time=%04u-%03uT%02u:%02u:%02u.%04u "
        "endian=%s encoding=%u exponent=%u length=%u samples=%u rate=%.17g "
        "data_offset=%u blockette_count=%u\n",
        static_cast<unsigned long long>(record.streamOffset), record.recordIndex,
        record.identity.sequence, record.identity.quality, record.identity.network,
        record.identity.station, record.identity.location, record.identity.channel,
        record.time.year, record.time.dayOfYear, record.time.hour, record.time.minute,
        record.time.second, record.time.tenthMilli,
        record.endian == Endian::Little ? "little" : "big", record.encodingCode,
        record.recordLengthExponent, record.recordLength, record.sampleCount,
        record.sampleRate, record.dataOffset, record.blocketteCount);
  }

  void onBlockette(const BlocketteInfo& blockette) noexcept override {
    std::printf("BLOCKETTE record=%u offset=%u type=%u link=%u next=%u link_mode=%s",
                blockette.recordIndex, blockette.offset, blockette.type,
                blockette.linkField, blockette.nextOffset,
                blockette.linkIsOffset ? "offset" : "length");
    if (blockette.has1000) {
      std::printf(" 1000(encoding=%u word_order=%u exponent=%u length=%u)",
                  blockette.encoding, blockette.wordOrder, blockette.lengthExponent,
                  blockette.declaredRecordLength);
    }
    if (blockette.has1001) {
      std::printf(" 1001(quality=%u micro_offset=%d frames=%u)",
                  blockette.timingQuality, static_cast<int>(blockette.microsecondOffset),
                  blockette.frameCount);
    }
    if (blockette.has100) {
      std::printf(" 100(rate=%.17g)", blockette.sampleRate);
    }
    std::printf("\n");
  }

  void onWave(const WaveSlice& wave) noexcept override {
    std::printf("WAVE record=%u base=%u count=%u offset=%llu type=%s encoding=%u",
                wave.recordIndex, wave.sampleIndexBase, wave.sampleCount,
                static_cast<unsigned long long>(wave.streamOffset),
                wave.isDouble ? "float64" : "int32", wave.encodingCode);
    if (show_values_) {
      std::printf(" values=[");
      if (!wave.isDouble) {
        for (std::uint32_t i = 0; i < wave.sampleCount; ++i) {
          if (i != 0) std::printf(",");
          std::printf("%d", wave.int32Samples[i]);
        }
      } else {
        for (std::uint32_t i = 0; i < wave.sampleCount; ++i) {
          if (i != 0) std::printf(",");
          std::printf("%.17g", wave.float64Samples[i]);
        }
      }
      std::printf("]");
    } else if (wave.sampleCount != 0) {
      if (!wave.isDouble) {
        std::printf(" first=%d", wave.int32Samples[0]);
      } else {
        std::printf(" first=%.17g", wave.float64Samples[0]);
      }
    }
    std::printf("\n");
  }

private:
  bool show_values_;
};

void print_usage(const char* program) noexcept {
  std::printf("usage: %s [--byte] [--chunk N] [--values] [miniSEED-file|-]\n", program);
}

}  // namespace

int main(int argc, char** argv) {
  const char* path = nullptr;
  std::size_t chunk_size = 4096;
  bool byte_feed = false;
  bool show_values = false;

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
      print_usage(argv[0]);
      return 0;
    }
    if (std::strcmp(argv[i], "--byte") == 0) {
      byte_feed = true;
      continue;
    }
    if (std::strcmp(argv[i], "--values") == 0) {
      show_values = true;
      continue;
    }
    if (std::strcmp(argv[i], "--chunk") == 0) {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for --chunk\n");
        return 2;
      }
      chunk_size = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
      if (chunk_size == 0 || chunk_size > 4096U) {
        std::fprintf(stderr, "invalid --chunk value\n");
        return 2;
      }
      continue;
    }
    if (path != nullptr) {
      std::fprintf(stderr, "unexpected extra argument: %s\n", argv[i]);
      return 2;
    }
    path = argv[i];
  }

  FILE* file = stdin;
  if (path != nullptr && std::strcmp(path, "-") != 0) {
    file = std::fopen(path, "rb");
    if (file == nullptr) {
      std::fprintf(stderr, "cannot open %s\n", path);
      return 2;
    }
  }

  PrintingSink sink(show_values);
  Decoder decoder(sink);
  std::uint8_t buffer[4096];
  const std::size_t read_size = byte_feed ? 1U : chunk_size;
  int exit_code = 0;

  while (true) {
    const std::size_t n = std::fread(buffer, 1, read_size, file);
    if (n == 0) {
      break;
    }
    if (decoder.feed(buffer, n) != Status::Ok) {
      const Error& error = decoder.error();
      std::fprintf(stderr, "ERROR code=%s(%u) offset=%llu record=%u: %s\n",
                   errorCodeName(error.code), static_cast<unsigned>(error.code),
                   static_cast<unsigned long long>(error.offset), error.record_index,
                   error.message);
      exit_code = 1;
      break;
    }
  }

  if (exit_code == 0 && std::ferror(file) != 0) {
    std::fprintf(stderr, "input read error\n");
    exit_code = 2;
  }
  if (exit_code == 0 && decoder.finish() != Status::Ok) {
    const Error& error = decoder.error();
    std::fprintf(stderr, "ERROR code=%s(%u) offset=%llu record=%u: %s\n",
                 errorCodeName(error.code), static_cast<unsigned>(error.code),
                 static_cast<unsigned long long>(error.offset), error.record_index,
                 error.message);
    exit_code = 1;
  }

  if (file != stdin) {
    std::fclose(file);
  }
  return exit_code;
}
