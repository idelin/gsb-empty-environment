# ebpf_verify

可嵌入 eBPF 控制面的零依赖 C++17 核验库，在 Map 创建与程序访问权限绑定前执行
全量安全校验，阻断 Map 越界读写、内核指针/锁状态泄漏与跨租户尾调用提权。

## 目录结构

- `include/ebpf_verify/types.hpp`：Map、布局、访问、尾调用等输入描述与配置。
- `include/ebpf_verify/result.hpp`：错误码、`Issue` 与 `ValidationResult`。
- `include/ebpf_verify/verifier.hpp`：唯一对外门面 `ebpf_verify::Verifier`
  及 64 位溢出/区间重叠纯函数。
- `src/`：静态库实现，拆分为 Map 参数、值布局/访问、尾调用图三个子校验器。
- `tests/`：零依赖自研测试框架与 33 个单元/集成测试。

## 构建

严格按 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（另加
`-Wsign-conversion -pedantic`）编译，库本身只使用 C++ 标准库：

```sh
make            # 生成 build/libebpf_verify.a
make test       # 编译并运行全部测试
```

也可使用 CMake：

```sh
cmake -S . -B cmake-out
cmake --build cmake-out
ctest --test-dir cmake-out
```

## 核心 API

```cpp
ebpf_verify::Verifier verifier;
verifier.validate_map(map, program_requests_write);
verifier.validate_layout(map, layout);
verifier.validate_access(map, layout, access);
verifier.validate_accesses(map, layout, accesses);
verifier.validate_tail_calls(maps, programs, edges);
verifier.validate_all(maps, layouts, accesses, programs, edges);
```

所有失败都以 `ValidationResult::issues()` 返回，输入畸形不会抛异常；每个
`Issue` 携带稳定的 `ErrorCode`、关联 Map/程序 ID 与可读原因。

## 校验语义

### 1. `map_create` 参数

- `RINGBUF`：`key_size == 0`、`value_size == 0`，`max_entries` 是 2 的幂且
  为 4 KiB 页的整数倍（至少一页）。
- `ARRAY`/`PROG_ARRAY`/`PERCPU_ARRAY`：`key_size == 4`；`PROG_ARRAY` 额外要求
  `value_size == 4`。
- `PERCPU_*`：依次检查 `value_size * num_possible_cpus` 与
  `单值 * max_entries` 的 uint64 乘法溢出，并执行单值配额与总内存配额。
- `map_flags`：未知/保留位非零即拒绝；按类型拒绝不允许的标志；
  `BPF_F_RDONLY_PROG | BPF_F_WRONLY_PROG` 互斥；非 HASH 类预分配类型携带
  `BPF_F_NO_PREALLOC` 即拒绝；程序写请求与 `BPF_F_RDONLY_PROG` 冲突即拒绝。

### 2. 值结构与程序访问

- `bpf_spin_lock` 按 4 字节对齐，`bpf_timer` 与 `bpf_kptr` 按 8 字节对齐。
- 特殊字段区间不得越过 `value_size`，字段之间不得重叠（半开区间判定）。
- `PERCPU_*`、`RINGBUF`、`PROG_ARRAY` 中禁止 `bpf_spin_lock`/`bpf_timer`；
  `bpf_kptr` 不受该禁令限制。
- 每条访问描述先做 `[offset, offset + size)` 加法溢出与越界检查，再拒绝任何
  覆盖特殊字段原始字节的读或写，防止 kptr 泄漏与锁/定时器状态被破坏。

### 3. PROG_ARRAY 尾调用

- 目标 Map 必须是 `BPF_MAP_TYPE_PROG_ARRAY`，索引必须落在 `max_entries` 内。
- 跨租户跳转、调用方使用他租户 PROG_ARRAY、低权限跳转到高权限程序均被拒绝。
- 静态尾调用图执行 DFS 三色标记，跨 Map 环路报
  `TAIL_CALL_RECURSION_CYCLE`；无环时用记忆化 DFS 求最长链，超过 33 条
  tail-call 边报 `TAIL_CALL_DEPTH_EXCEEDED`（恰好 33 次允许）。

## 测试覆盖

`tests/` 覆盖各类合法 Map、非 2 的幂/非页对齐 RINGBUF、PERCPU uint64
乘法溢出与配额、`bpf_timer`/`bpf_kptr` 越界与访问覆盖、标志冲突与保留位、
跨租户/越权尾调用、跨 Map 环路及 33 次深度边界，以及 `validate_all` 集成策略。
