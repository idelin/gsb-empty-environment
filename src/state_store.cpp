#include "gsb/yubi_otp/state_store.hpp"

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <utility>

#include "gsb/yubi_otp/crc16.hpp"
#include "gsb/yubi_otp/hex.hpp"
#include "gsb/yubi_otp/otp.hpp"

#if defined(__APPLE__) || defined(__linux__)
#include <unistd.h>
#define GSB_YUBI_HAVE_GETPID 1
#endif

namespace gsb::yubi {

namespace {

namespace fs = std::filesystem;

constexpr char kRecordMagic[4] = {'G', 'S', 'Y', '1'};
constexpr uint8_t kRecordVersion = 1;
constexpr std::size_t kRecordSize = 17;
constexpr std::size_t kCrcCoveredBytes = 15;
constexpr std::size_t kCrcFieldOffset = 15;
constexpr uint8_t kFlagSeen = 0x01;

void encode_record(const PublicId& public_id, const CounterState& state,
                   uint8_t record[kRecordSize]) noexcept {
  std::memcpy(record, kRecordMagic, sizeof(kRecordMagic));
  record[4] = kRecordVersion;
  std::memcpy(record + 5, public_id.data(), kPublicIdBytes);
  store_le_u16(record + 11, state.use_ctr);
  record[13] = state.session_ctr;
  record[14] = state.seen ? kFlagSeen : 0x00;
  const uint16_t record_crc = crc16_iso13239(record, kCrcCoveredBytes);
  store_le_u16(record + kCrcFieldOffset, record_crc);
}

Error decode_record(const uint8_t record[kRecordSize], const PublicId& public_id,
                   CounterState& state) noexcept {
  if (std::memcmp(record, kRecordMagic, sizeof(kRecordMagic)) != 0)
    return Error::StateStoreError;
  if (record[4] != kRecordVersion) return Error::StateStoreError;
  if (std::memcmp(record + 5, public_id.data(), kPublicIdBytes) != 0)
    return Error::StateStoreError;
  if ((record[14] & static_cast<uint8_t>(~kFlagSeen)) != 0)
    return Error::StateStoreError;

  const uint16_t stored_crc = load_le_u16(record + kCrcFieldOffset);
  const uint16_t actual_crc = crc16_iso13239(record, kCrcCoveredBytes);
  if (stored_crc != actual_crc) return Error::StateStoreError;

  state.use_ctr = load_le_u16(record + 11);
  state.session_ctr = record[13];
  state.seen = (record[14] & kFlagSeen) != 0;
  return Error::Ok;
}

}  // namespace

Error InMemoryStateStore::load(const PublicId& public_id, CounterState& state) {
  const auto it = states_.find(public_id);
  if (it == states_.end()) {
    state = CounterState{};
    return Error::Ok;
  }
  state = it->second;
  return Error::Ok;
}

Error InMemoryStateStore::persist(const PublicId& public_id, const CounterState& state) {
  states_[public_id] = state;
  return Error::Ok;
}

bool InMemoryStateStore::contains(const PublicId& public_id) const {
  return states_.find(public_id) != states_.end();
}

void InMemoryStateStore::clear() { states_.clear(); }

std::size_t InMemoryStateStore::size() const { return states_.size(); }

FileStateStore::FileStateStore(std::string directory) : directory_(std::move(directory)) {}

std::string FileStateStore::state_file_path(const std::string& directory,
                                           const PublicId& public_id) {
  std::string path = directory;
  if (!path.empty() && path.back() != '/') path.push_back('/');
  path += hex_encode(public_id);
  path += ".state";
  return path;
}

Error FileStateStore::load(const PublicId& public_id, CounterState& state) {
  const std::string path = state_file_path(directory_, public_id);
  std::error_code ec;
  if (!fs::exists(path, ec) || ec) {
    state = CounterState{};
    return Error::Ok;  // 尚无状态记录：首次核验建立基线
  }

  std::ifstream input(path, std::ios::binary);
  if (!input) return Error::StateStoreError;

  uint8_t record[kRecordSize] = {};
  input.read(reinterpret_cast<char*>(record), static_cast<std::streamsize>(kRecordSize));
  if (input.gcount() != static_cast<std::streamsize>(kRecordSize))
    return Error::StateStoreError;

  uint8_t trailing = 0;
  input.read(reinterpret_cast<char*>(&trailing), 1);
  if (input.gcount() != 0) return Error::StateStoreError;  // 存在多余字节
  if (!input.eof() && !input.good()) return Error::StateStoreError;

  return decode_record(record, public_id, state);
}

Error FileStateStore::persist(const PublicId& public_id, const CounterState& state) {
  std::error_code ec;
  fs::create_directories(directory_, ec);
  if (ec) return Error::StateStoreError;

  const std::string path = state_file_path(directory_, public_id);
  uint8_t record[kRecordSize] = {};
  encode_record(public_id, state, record);

  std::string temp_path = path + ".tmp.";
#if defined(GSB_YUBI_HAVE_GETPID)
  temp_path += std::to_string(static_cast<unsigned long>(::getpid()));
#else
  temp_path += "0";
#endif

  {
    std::ofstream output(temp_path, std::ios::binary | std::ios::trunc);
    if (!output) return Error::StateStoreError;
    output.write(reinterpret_cast<const char*>(record),
                 static_cast<std::streamsize>(kRecordSize));
    output.flush();
    if (!output) return Error::StateStoreError;
  }

  fs::rename(temp_path, path, ec);
  if (ec) {
    std::error_code remove_ec;
    fs::remove(temp_path, remove_ec);
    return Error::StateStoreError;
  }
  return Error::Ok;
}

}  // namespace gsb::yubi
