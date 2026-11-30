QUIC 对端可以连续发送 NEW_CONNECTION_ID 与 RETIRE_CONNECTION_ID，攻击者借此让本端保存海量连接 ID，或让每次退役都触发本端补发新 ID 以放大流量。本项目提供一个供 C++17 QUIC 帧处理循环调用的连接 ID 管理库。

## API

核心入口位于 `include/quic/connection_id_manager.h`：

- `on_new_connection_id()` 校验并处理对端发送的 NEW_CONNECTION_ID。
- `on_retire_connection_id()` 校验对端发送的 RETIRE_CONNECTION_ID，并在必要时返回已分配的补发序号。
- `begin_packet()` / `end_packet()` 标记一个接收数据包的处理范围；一个包内最多授予一次补发。
- `ConnectionIdManagerConfig::active_connection_id_limit` 对应本端传输参数，默认值为 QUIC 要求的最小值 2。

错误码映射到 QUIC 传输错误：

- CID 长度不在 1 到 20，或 `retire_prior_to > sequence_number`：`FRAME_ENCODING_ERROR`。
- 同序号 CID/重置令牌不同、零长度 CID 连接收到 NEW_CONNECTION_ID、非法 RETIRE_CONNECTION_ID：`PROTOCOL_VIOLATION`。
- 执行 `retire_prior_to` 后仍超过活动 CID 限制：`CONNECTION_ID_LIMIT_ERROR`。

重复 NEW_CONNECTION_ID 与重复 RETIRE_CONNECTION_ID 都是幂等的。补发序号由管理器分配，累计补发数不会超过唯一退役序号数。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```
