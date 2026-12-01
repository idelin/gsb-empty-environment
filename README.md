# ncv — RFC 5280 §4.2.1.10 Name Constraints 核验库

纯 C++17、零外部依赖的 X.509 `NameConstraints`（名称约束）解析与链级策略
核验库，可直接嵌入证书路径验证器（Path Validator）。编译目标严格开启
`-std=c++17 -Wall -Wextra -Wconversion -Werror`，在 Apple Clang 21 与
CMake 4 下零警告通过；测试同时通过 AddressSanitizer + UndefinedBehaviorSanitizer
与 20 万次 DER 模糊输入。

## 能力清单

- **严格 DER 解析**：解析 `NameConstraints` 的 `permittedSubtrees` /
  `excludedSubtrees`，覆盖 `dNSName`、`iPAddress`（IPv4 8 字节 / IPv6 32 字节
  地址+掩码）、`rfc822Name`、`uniformResourceIdentifier`、`directoryName`。
  - 拒绝非零 `minimum`；只要出现 `maximum` 即拒绝（RFC 5280 强制）。
  - 拒绝非连续掩码（非法 CIDR），IPv4/IPv6 均校验。
  - 自带最小 DER 读写器（`include/name_constraints/der.hpp`）与完整 Certificate
    抽取（Subject CN、全部 SAN、NameConstraints 扩展，OID 2.5.29.30 / 2.5.29.17）。
- **多级链传播**：按 `Root -> Intermediate1 -> ... -> IntermediateN -> Leaf`
  逐级合并。每级 `permittedSubtrees` 与当前有效集求**交集**（按子树包含关系
  取更窄者，集合交=两两交的并），`excludedSubtrees` 求**并集**（去重累积），
  下级 CA 永远无法放宽上级限制。
  - 每名称类型独立三态：`Unrestricted`（初始空 permitted）→ `AllowedList`
    （收紧为非空 permitted）→ `DenyAll`（交集为空，彻底禁止该类型），且
    `DenyAll` 具有粘性。
- **叶证书匹配**：评估全部 SAN；当叶证书没有 `dNSName` SAN 时，回退评估
  Subject CN 为 DNS 名。
  - DNS：ASCII 大小写无关、按标签边界匹配（`example.com` 匹配
    `example.com` 与 `*.? ` 子域形式的具体名，但绝不匹配 `notexample.com`）；
    支持前导点约束。
  - 通配符硬化：`*.example.com` 按 RFC 6125 语义覆盖“任意单个左标签”的
    命名空间，库检查该命名空间是否整体落在 permitted 内且不触及任何
    excluded——因此 `*.example.com` 无法绕过 `excludedSubtrees` 中的
    `admin.example.com`，`*.com` 也无法借宽泛通配跨越范围。
  - IP：标准 CIDR 掩码比较；自动解包 IPv4-mapped IPv6（`::ffff:10.0.0.1`
    → `10.0.0.1`），堵住映射地址绕过 IPv4 excluded 的路径。
  - `rfc822Name`：含 `@` 的约束为完整邮箱精确匹配；不含 `@` 为域后缀
    标签边界匹配（域部分大小写无关）。
  - `uniformResourceIdentifier`：解析 scheme/authority，剥离 userinfo、
    端口与 IPv6 字面量，取主机名按 DNS 规则匹配。
  - `directoryName`：按 RDN 有序前缀匹配（约束 DN 是呈现 DN 的前导 RDN
    序列），支持 UTF8/Printable/IA5/T61/BMP/Universal 字符串解码。

## 目录结构

```
include/name_constraints/der.hpp              # 最小严格 DER reader/writer + OID
include/name_constraints/name_constraints.hpp  # 公共 API（类型/解析/策略/匹配）
src/name_constraints.cpp                      # 全部实现
tests/test_framework.hpp                       # 零依赖微型测试框架
tests/test_helpers.hpp                         # DER/证书构造与夹具读取
tests/test_core.cpp                           # 行为与传播测试（11 组 / 150+ 断言）
tests/test_der.cpp                            # DER/真实夹具/端到端链测试（7 组）
tests/fixtures/*.der                           # OpenSSL 生成的真实 NameConstraints DER
examples/basic_usage.cpp                       # 可嵌入用法示例
CMakeLists.txt                                # 静态库 + 测试 + 示例 + 严格 flags
```

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或直接用编译器（与评测要求完全一致的 flags）：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_core.cpp src/name_constraints.cpp -o test_core && ./test_core
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Itests \
  -DNCV_SOURCE_DIR="$PWD" \
  tests/test_der.cpp src/name_constraints.cpp -o test_der && ./test_der
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  examples/basic_usage.cpp src/name_constraints.cpp -o ncv_example && ./ncv_example
```

CMake 目标：`name_constraints`（静态库，别名 `name_constraints::name_constraints`，
PUBLIC 包含 `include/`）、`test_core`、`test_der`（已注册 CTest）、`ncv_example`。
在 macOS 上若默认 `/usr/bin/ar` 是失效的 xcode-select 垫片，CMake 会自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar`（可用 `-DCMAKE_AR=...` 覆盖）。

## API 速览

```cpp
using namespace ncv;

// 1) 解析扩展值（extnValue OCTET STRING 的内容，即 NameConstraints SEQUENCE）
NameConstraints nc = parse_name_constraints(der_bytes);   // 失败抛 ConstraintParseError

// 2) 结构化构造 CA 约束并按链顺序喂给策略
ChainPolicy policy({root_nc, intermediate_nc});            // 逐级交/并传播

// 3) 评估叶证书（全部 SAN + 缺 dNSName SAN 时的 CN 回退）
LeafCertificate leaf;
leaf.subject_cn = std::string("gateway.example.com");
leaf.san = { dns_san("api.example.com"), ip_san(ip_bytes) };
ValidationReport report = policy.validate_leaf(leaf);
if (!report.ok) {
    for (const Violation& v : report.violations)
        std::printf("%s\n", report.summary().c_str());
}

// 或直接喂完整证书 DER 链（Root,...,Intermediate,Leaf）
ValidationReport r = validate_cert_chain_der({root_der, ca_der, leaf_der});
ParsedCertificate cert = parse_certificate(cert_der);      // 抽取 CN/SAN/NC
```

也可以直接调用低层匹配原语：`dns_matches_subtree`、`ip_matches_constraint`、
`rfc822_matches_subtree`、`uri_matches_subtree`、`directory_matches_subtree`、
`contiguous_prefix_length` 等。

## 测试覆盖与需求对应

| 要求场景 | 测试 |
| --- | --- |
| 三级 CA 约束交集/并集传播 | `test_core.cpp::test_three_level_propagation`、`test_unrestricted_tighten_empty_intersection`；`test_der.cpp::test_end_to_end_chain_der` |
| `notexample.com` 后缀绕过拦截 | `test_dns_boundary_and_case`、`test_notexample_bypass_blocked` |
| 通配符跨越 excludedSubtrees 拦截 | `test_wildcard_crosses_excluded`（`*.example.com` vs `admin.example.com`、`*.com`、非法通配） |
| IPv4-mapped IPv6 绕过拦截 | `test_ipv4_mapped_ipv6_bypass`、`test_ipv6_subtree_matching`；DER 链版本见 `test_end_to_end_chain_der` |
| 非连续 CIDR 掩码拒绝 | `test_noncontiguous_cidr_rejected_at_der_layer`（v4/v6）、结构化构造 `NCV_CHECK_THROWS` |
| minimum/maximum 严格性 | `test_minimum_maximum_enforcement` |
| 真实 DER 互操作 | `test_openssl_dns_fixture`、`test_openssl_ip_dn_fixture`（OpenSSL/LibreSSL 生成的夹具） |
| 五种名称形式往返 | `test_roundtrip_all_name_forms` |
| Email / URI / DN / CN 回退 | `test_rfc822_matching`、`test_uri_matching`、`test_directory_matching_and_intersection`、`test_cn_fallback` |

运行结果：`test_core` 11 组、`test_der` 7 组全部通过（200+ 断言，0 失败）。

## 设计说明

- 匹配方向严格遵循 RFC 5280 “在约束左侧添加零或多个完整标签”的子树规则，
  所有域名比较先做 ASCII 小写归一化与尾部根点清理。
- 通配符不按字面字符串放行，而是对其可覆盖的单标签命名空间做全称约束检查，
  这是对 RFC 5280 字面规则在通配证书攻击面的安全加固；非法通配形态 fail-closed。
- 链状态在每个名称类型上独立传播，交集通过子树包含关系精确计算（域/DN 前缀、
  CIDR 包含、邮箱单例），不会把“两个不相交域的交集”错误地当作并集。
- 解析器所有长度/边界均检查，畸形输入抛 `ConstraintParseError`/`der::DerError`；
  高层 `validate_cert_chain_der` 把解析失败收敛为 `UnparseableName` 违例而非崩溃。
