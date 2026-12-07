嵌入式终端引导加载器安全审计宿主需要一个纯 C++17 标准库实现的 AVB 2.0 二进制元数据核验库，在挂载系统镜像前对原始字节流中的 VBMeta 镜像头、描述符链表及防回滚槽位执行严格校验。库须按大端序解析 256 字节 AvbVBMetaImageHeader（校验魔数 "AVB0"、主次版本号、authentication_data_block_size 与 auxiliary_data_block_size 64 字节对齐且相加无 64 位溢出、算法类型、64 位 rollback_index、flags 及各类偏移/长度边界），通过调用方注入的签名验证回调核实公钥与认证块一致性。随后遍历 auxiliary 数据区内的 TLV 描述符（AvbChainPartitionDescriptor、AvbHashDescriptor、AvbHashtreeDescriptor），对链式子分区递归核验其公钥与父描述符声明的期望公钥完全一致、校验 rollback_index_location（1 至 31）无重复占用且各级 rollback_index 不低于设备防篡改存储中的单调槽位值；同时拦截 LOCKED 锁定启动状态下开启 VERIFICATION_DISABLED 或 HASHTREE_DISABLED 标志、链式分区成环引用、超限嵌套深度、哈希树盐值/根摘要越界以及描述符尾部畸形填充。交付源码与单元测试，覆盖合法多级链验证、锁定态禁用标志拦截、回滚槽冲突与成环链阻断。

---

# avb_audit — AVB 2.0 VBMeta 严格核验库

纯 C++17 标准库实现，无第三方依赖、不内置密码学原语：签名/公钥校验由宿主通过回调注入，链式子镜像由宿主提供加载器，防回滚槽位由宿主的可信存储读取回调提供。

## 目录结构

- `include/avb_audit/avb_audit.h`：公共 API（`AuditVbMeta`、`AuditOptions`、`AuditReport`、错误码、回调类型）。
- `src/avb_audit.cpp`：大端有界读取、256 字节头部解析、认证块/描述符严格解析、递归链审计与全部安全策略。
- `tests/sha256.*`：仅测试用的自包含 SHA-256（模拟签名方案）。
- `tests/vbmeta_fixture.*`：按 AVB 2.0 布局构造合法/畸形 VBMeta 的 builder、模拟签名回调、回滚槽与分区注册表。
- `tests/test_avb_audit.cpp`：13 个测试用例、100+ 项断言的轻量单元测试（自带 runner，无需 gtest）。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
# 或直接运行
./build/avb_audit_tests
```

已在 Apple Clang 21 / CMake 4.2 下以 `-Wall -Wextra -Wpedantic -Wshadow -Werror` 干净构建通过，并通过 ASan+UBSan 运行。若 macOS 无头沙箱中 `/usr/bin/ar`、`/usr/bin/ranlib` 是失效的 xcode-select 垫片，`CMakeLists.txt` 会自动回退到 `/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`。

## 使用示例

```cpp
#include "avb_audit/avb_audit.h"

using namespace avb_audit;

AuditOptions options;
options.boot_state = BootState::Locked;
options.max_chain_depth = 8;

// 宿主注入的密码学校验：用认证块中的公钥核验签名与哈希。
options.verify_signature = [](const SignatureRequest& req) -> bool {
    // req.signed_data = 256B 头部 || 整个 auxiliary 块（规范签名消息）
    // req.public_key / req.hash / req.signature 为认证块内声明区域
    return HostVerifyAvbSignature(req);
};

// 按分区名读取链式子 VBMeta 镜像（通常来自分区/AVB footer 定位）。
options.load_chain_image = [](const std::string& name,
                              std::vector<uint8_t>* out) -> bool {
    return HostReadPartitionVbMeta(name, out);
};

// 读取 RPMB/TEE/熔丝中的单调回滚槽值；槽位不存在返回 false（按 0 处理）。
options.read_rollback_index = [](uint32_t location, uint64_t* value) -> bool {
    return HostReadRollbackSlot(location, value);
};

// 可选：钉住根公钥，要求根认证块公钥逐字节相等。
options.expected_root_key = root_key.data();
options.expected_root_key_size = root_key.size();

AuditReport report = AuditVbMeta(root_bytes.data(), root_bytes.size(), options);
if (!report.ok) {
    // report.error / report.error_message / report.chain_path 给出拦截原因
    fprintf(stderr, "AVB audit rejected: %s: %s\n",
            ErrorCodeName(report.error), report.error_message.c_str());
    return -1;
}
// report.levels 为深度优先遍历的全部已核验层级及其描述符。
```

## 校验与拦截清单

- 头部：`AVB0` 魔数；`required_libavb_version_major==1`、minor 不高于支持的 0；两个块大小 64 字节对齐；块大小之和与 `+256` 均做 u64 溢出检查且不超出字节流；`algorithm_type` 限定 0..4；`flags` 仅允许 bit0/bit1；release 字符串 NUL/零填充与 80 字节保留区必须为零；全部 offset/size 做溢出与边界检查。
- 认证块：NONE 算法要求空认证块；签名算法要求 hash 长度与算法摘要一致（sha256=32/sha512=64）、签名与公钥非空且区域不越界/不重叠；严格模式下声明区域之外的认证块字节必须为零；回调对「头部+辅助块」规范消息完成公钥/哈希/签名一致性核验。
- 描述符：通用 TLV 走查要求 `num_bytes_following` 自洽且恰好耗尽描述符区域；Chain/Hash/Hashtree/Property/Cmdline 逐字段大端解析并要求描述符内无剩余尾部字节；分区名与哈希算法名做字符集/已知算法校验；哈希摘要长度必须与算法匹配；salt/root_digest 长度经有界读取防越界；辅助块中描述符区域之外的填充必须全零。
- 链递归：子镜像认证块公钥与父 Chain 描述符公钥逐字节常量时间比较；槽位位置策略为 `[1,31]` 且整棵树全局唯一；子镜像头部 location 必须与链描述符 location 一致；每层 `rollback_index` 不得低于可信存储槽值（相等允许）；DFS 祖先名集合检测成环；链深超过 `max_chain_depth` 拦截；加载器缺失/失败拦截。
- 启动策略：`Locked` 下任何层级出现 `VERIFICATION_DISABLED` 或 `HASHTREE_DISABLED` 即拒绝（`Unlocked` 允许并在报告中保留 flags）。

## 测试覆盖映射

- `TestLegalMultiLevelChain`：根→vendor→system_ext→product 四级链、不同密钥/槽位/索引、公钥钉扎、槽位相等边界、描述符解析与报告顺序（29 项断言）。
- `TestLockedDisableFlagsBlocked`：两种禁用标志、组合标志、Unlocked 放行、链式子层级标志拦截。
- `TestRollbackSlotConflicts`：根/链回滚值低于存储值、槽位重复、location=0/32/33 与链 location=32 非法。
- `TestChainCycleBlocking`：A→B→A 环与自环；`TestChainDepthLimit`：深度上限触发与上限内全链通过。
- 其余：密钥不匹配、回调契约/拒绝/异常/篡改检测、头部 13 类畸形、hashtree 盐/根摘要越界与长度不匹配、描述符尾部填充/区域越界/未知 tag、NONE 算法、Property/Cmdline 描述符、无槽位读取器默认 0、SHA-256 已知向量。

测试中的模拟签名为 `SHA256(domain || key_len || key || SHA256(header||aux))`，仅用于在无真实 RSA 后端时端到端验证回调契约与篡改检测；接入真实引导加载器时替换为宿主的 RSA/AVB 公钥校验回调即可，库代码无需改动。
