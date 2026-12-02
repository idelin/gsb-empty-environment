# lldp-cpp17 — 可嵌入的零依赖 LLDP 编解码与邻接状态表

面向数据中心二层拓扑发现守护进程的 C++17 静态库，仅使用标准库，可直接以源码或静态库方式嵌入。

## 模块

- `include/lldp/tlv_codec.hpp` / `.cpp`
  - 精确实现 TLV 头 7 位类型 + 9 位长度（0..511）编解码，覆盖全部标准 TLV
    （End、Chassis ID、Port ID、TTL、端口/系统描述、系统名、系统能力、管理地址）、
    保留类型 TLV（9..126 原样透传）以及组织自定义 TLV（Type 127，3 字节 OUI +
    1 字节子类型 + 负载）。
  - 严格帧校验状态机：强制 TLV 必须按 Chassis ID → Port ID → TTL 顺序出现且唯一，
    拦截缺失、乱序、重复、字段畸形、声明长度越界、截断头部、缺失 End TLV 等情况，
    所有读取均经有界游标检查，不产生越界访问。
  - 错误以 `DecodeError` 枚举 + 出错偏移返回，不抛异常。
- `include/lldp/adjacency_table.hpp` / `.cpp`
  - 邻居以 `(ChassisID, PortID)` 为键，同一本地端口可隔离多个邻居。
  - 每端口有界容量表，溢出策略 `RejectNew`（丢弃并记 `too_many_neighbors`）或
    `EvictOldest`（驱逐最久未刷新邻居后准入）。
  - `TTL=0` 关闭帧立即驱逐并发出 `removedShutdown` 事件；虚拟时钟
    （`VirtualClock`）驱动毫秒级到期老化，`age_expired()` 发出 `removedAged`。
  - 邻居新增、刷新（含字段级 `AttributeDiff` 差异：TTL、系统名/描述、能力、
    管理地址、组织 TLV 等）、驱逐、拒绝全部输出 `NeighborEvent`，并维护
    `PortStats` 计数。
  - 生产环境可注入 `SteadyClock`，测试注入 `VirtualClock`。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

# 越界/未定义行为验证（沙箱内 LSan 不可用时加 ASAN_OPTIONS=detect_leaks=0）
cmake -S . -B build-asan -DLLDP_ENABLE_SANITIZERS=ON
cmake --build build-asan -j
ctest --test-dir build-asan
```

测试（零依赖自研微型断言框架，共 20 个用例）：

- `tests/test_tlv_codec.cpp`：7/9 位头部边界、全 TLV 往返字节一致、乱序/重复/
  截断/畸形/End TLV 拦截、所有合法前缀切片零越界。
- `tests/test_adjacency.cpp`：同端口多邻居隔离、TTL=0 立即驱逐与通知、
  虚拟时钟到期时刻老化、两种溢出策略与 `tooManyNeighbors` 统计、字段级差异事件、
  畸形帧不触表、每端口独立容量配置。
- `tests/test_fuzz.cpp`：2 万随机/半随机字节流 + 3 万随机邻居搅动，
  在 ASan/UBSan 下验证零越界、容量不变量与参考拓扑逐轮一致。

`examples/demo.cpp` 展示编码、入表、老化与关闭帧的完整嵌入用法。
