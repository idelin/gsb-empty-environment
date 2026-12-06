#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "gsb/yubi_otp/error.hpp"
#include "gsb/yubi_otp/types.hpp"

namespace gsb::yubi {

// 每枚令牌持久化的防重放状态。seen=false 表示从未观测到该 Public ID，
// 首次核验到的合法 OTP 直接建立基线（不要求计数器从 0 开始）。
struct CounterState {
  uint16_t use_ctr = 0;
  uint8_t session_ctr = 0;
  bool seen = false;

  bool operator==(const CounterState& other) const noexcept {
    return seen == other.seen && use_ctr == other.use_ctr &&
           session_ctr == other.session_ctr;
  }
};

// 状态存储抽象：嵌入式部署可实现为 Flash/KV/数据库后端；
// 库自带内存实现与本地文件实现。所有实现必须保证 persist 成功后状态可见。
class IStateStore {
 public:
  virtual ~IStateStore() = default;

  // 读取某 Public ID 的状态。文件/记录不存在时返回 Ok 且 state.seen=false。
  // 记录存在但损坏/校验失败时返回 StateStoreError（调用方必须 fail-closed）。
  virtual Error load(const PublicId& public_id, CounterState& state) = 0;

  // 原子地持久化新状态（仅在计数器策略判定通过后调用）。
  virtual Error persist(const PublicId& public_id, const CounterState& state) = 0;
};

// 进程内存储，主要用于单元测试与无持久化需求的场景。
class InMemoryStateStore final : public IStateStore {
 public:
  Error load(const PublicId& public_id, CounterState& state) override;
  Error persist(const PublicId& public_id, const CounterState& state) override;

  bool contains(const PublicId& public_id) const;
  void clear();
  std::size_t size() const;

 private:
  std::map<PublicId, CounterState> states_;
};

// 本地目录文件存储：每枚令牌一个 `<public_id_hex>.state` 二进制记录，
// 记录带魔数、版本与 CRC-16 完整性保护，写入采用临时文件 + 原子 rename。
class FileStateStore final : public IStateStore {
 public:
  explicit FileStateStore(std::string directory);

  Error load(const PublicId& public_id, CounterState& state) override;
  Error persist(const PublicId& public_id, const CounterState& state) override;

  const std::string& directory() const noexcept { return directory_; }
  static std::string state_file_path(const std::string& directory,
                                    const PublicId& public_id);

 private:
  std::string directory_;
};

}  // namespace gsb::yubi
