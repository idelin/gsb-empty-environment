# xfrm_audit — XFRM SPD/SAD 形式化审计库

面向多租户混合云 IPSec VPN 网关控制面的 C++17 核验库。在向 Linux 内核
XFRM 子系统下发 SPD（安全策略库）与 SAD（安全关联库）配置之前，对多维
流量选择器与关联 SA 的密码学/防重放配置执行遮蔽（shadowing）与明文
泄漏审计。

- 零外部依赖，纯头文件库（`include/xfrm_audit/`），C++17。
- 以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。
- 128 位前缀区间运算为可移植实现（`U128`，不依赖 `__int128`）。

## 功能

1. **多维几何切分与遮蔽分析**（`cube.hpp`, `shadow.hpp`）
   - 选择器维度：源/目的 IPv4/IPv6 CIDR、协议、源/目的端口区间、
     `mark/mask`、`if_id`、方向 `IN/OUT/FWD`、优先级（数值小者优先）。
   - 精确的立方体交/差运算：`effective_cubes()` 给出每条策略的有效可达
     流量子集；`leaked_regions()` 计算高优先级 `BYPASS`/`ALLOW` 策略遮蔽
     低优先级 `PROTECT` 策略造成的明文泄漏区域，并以 CIDR 列表输出被
     遮蔽的敏感子网证据。
   - 被完全遮蔽的死策略以 `DEAD_POLICY` 报告。
2. **SA 模板与 SAD 一致性、密码学策略**（`sa_check.hpp`）
   - `PROTECT` 策略模板（Tunnel/Transport、ESP/AH、`reqid`、`spi`）与 SAD
     表项匹配：缺失（`SA_MISSING`）、隧道端点/`if_id` 不一致
     （`SA_MISMATCH`）。
   - 弱算法拦截：NULL 加密、DES/3DES、MD5/SHA1-96、非 AEAD 未配认证
     （`WEAK_CRYPTO`）。
   - 防重放：`replay_window >= 64`（可配），禁止关闭防重放，非 ESN 时窗
     口不得超过 31 位序号空间，同一 `reqid` 双向 SA 的 ESN 标志必须一致
     （`REPLAY`）。
   - 生命周期：软/硬字节与时间生命周期须满足 `soft < hard` 且硬上限不
     得为无限（防密钥永不轮换）（`LIFETIME`）。
3. **租户隔离与方向对称性**（`tenant.hpp`）
   - Tunnel 模式越权：外层隧道端点归属租户 A 而内层选择器覆盖租户 B 网
     段时报 `TENANT_VIOLATION`，附越权子网证据。
   - 双向不对称：`OUT` 方向 `PROTECT` 缺少覆盖其镜像选择器的 `IN` 方向
     `PROTECT` 时报 `ASYMMETRY`（明文包可绕过解密校验进入宿主）。
4. **审计入口**（`audit.hpp`）：`xfrm::audit(const AuditInput&)` 返回全部
   `Finding`（严重级别、类别、关联策略/SA id、消息、源/目的 CIDR 证据）。

## 构建与测试

```sh
cmake -B build && cmake --build build
ctest --test-dir build        # 或直接运行 build/xfrm_audit_tests
```

## 用法示例

```cpp
#include "xfrm_audit/audit.hpp"

xfrm::AuditInput in;

xfrm::Policy p;
p.id = 1;
p.dir = xfrm::Dir::OUT;
p.action = xfrm::Action::PROTECT;
p.priority = 100;
p.src = xfrm::Prefix::from_v4(0x0A010000u, 16);   // 10.1.0.0/16
p.dst = xfrm::Prefix::from_v4(0x0A020000u, 16);   // 10.2.0.0/16
p.tmpl.push_back(xfrm::SaTemplate{/*.reqid=*/1, /*.spi=*/0x100,
                                  xfrm::Mode::TUNNEL, xfrm::SecProto::ESP,
                                  xfrm::Prefix::from_v4(0xC0000201u, 32),
                                  xfrm::Prefix::from_v4(0xC0000202u, 32)});
in.policies.push_back(p);
// ... 填充 in.sad / in.tenants / in.opts ...

for (const xfrm::Finding& f : xfrm::audit(in)) {
  // f.cat, f.message, f.src_cidrs, f.dst_cidrs ...
}
```

## 目录结构

- `include/xfrm_audit/u128.hpp` — 可移植 128 位无符号整数
- `include/xfrm_audit/prefix.hpp` — 前缀/区间运算、区间→CIDR 切分、格式化
- `include/xfrm_audit/model.hpp` — SPD/SAD/租户/审计结果数据模型
- `include/xfrm_audit/cube.hpp` — 多维选择器立方体的交/差/覆盖
- `include/xfrm_audit/shadow.hpp` — 有效可达子集与明文泄漏区域计算
- `include/xfrm_audit/sa_check.hpp` — SA 一致性与密码学/防重放/生命周期校验
- `include/xfrm_audit/tenant.hpp` — 租户越权与方向不对称检测
- `include/xfrm_audit/audit.hpp` — 顶层审计入口
- `tests/` — 单元测试（自带极简测试框架，33 个用例）
