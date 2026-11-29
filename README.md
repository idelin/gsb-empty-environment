# Android GKI Boot Image Security Auditor

这是一个可嵌入的 C++17 静态库，用于在刷写或审核前离线校验 Android GKI
`boot.img` v3/v4 与 `vendor_boot.img` v3/v4。实现只依赖 C++ 标准库，
不执行镜像内容，也不依赖 Android 或第三方解析库。

## 审计能力

- `boot.img` v3/v4 固定 4 KiB 页布局、头部字段、`os_version` 防回滚基线、
  1536 字节 `cmdline` 终止符，以及 v4 Boot Signature 边界。
- `vendor_boot.img` v3/v4 变长页大小、头部字段、2048 字节 `cmdline`，
  以及 v4 Ramdisk 表、DTB 与 bootconfig 的声明区间。
- `vendor_ramdisk_table` 条目范围、类型、名称唯一性、区间重叠和尺寸总和。
- `cmdline` 与 v4 `bootconfig` 的安全参数拦截。
- bootconfig 20 字节尾部中的 12 字节 `#BOOTCONFIG\n` 魔数、payload 长度和
  32 位逐字节累加校验和。
- 所有尺寸运算使用 64 位带溢出检查的页对齐计算；同时检查节区页内填充和
  声明总页之后的非零隐藏载荷。

危险参数匹配不区分 ASCII 大小写，覆盖：

- `androidboot.selinux=permissive|disabled|0`
- `enforcing=0`
- `androidboot.veritymode=disabled|logging|off`
- `init=` / `androidboot.init=`
- `nokaslr`
- `cmdline` 和 `bootconfig` 中的非法控制字符

## 构建

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `android_boot_audit`，别名目标为
`android_boot_audit::android_boot_audit`。库和测试均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 接口

公共头文件为 `include/android_boot_audit/audit.h`。核心入口是
`android_boot_audit::ImageAuditor`：

```cpp
#include <android_boot_audit/audit.h>

android_boot_audit::AuditPolicy policy;
policy.minimum_os_version.major = 6;
policy.minimum_os_version.minor = 1;
policy.minimum_os_version.patch = 0;
policy.minimum_os_version.security_patch_year = 2025;
policy.minimum_os_version.security_patch_month = 1;

android_boot_audit::ImageAuditor auditor(policy);

const auto boot = auditor.AuditBootImage(boot_bytes);
const auto vendor = auditor.AuditVendorBootImage(vendor_bytes);
if (!boot.report.ok() || !vendor.report.ok()) {
  // 逐条读取 report.issues：code、offset、message。
}

const auto firmware = auditor.AuditFirmware(
    boot_bytes.data(), boot_bytes.size(),
    vendor_bytes.data(), vendor_bytes.size());
```

每个审计结果同时包含 `AuditReport` 和解析后的镜像信息：

- `BootImageInfo`：版本、尺寸、OS 版本、cmdline，以及 Header/Kernel/Ramdisk/
  Signature 的精确物理区间。
- `VendorBootImageInfo`：页大小、DTB 地址与尺寸、cmdline、Ramdisk 表、
  bootconfig 区间，以及每个 Ramdisk 条目的解析结果。

`AuditReport::ok()` 等价于没有 issue。`AuditReport::has(code)` 可用于让上层
门禁按错误类型做策略分流。所有 issue 都带有镜像内字节偏移。

## 严格性说明

- v3/v4 `boot.img` 的 `header_size` 必须分别为 1580/1584；页大小固定为
  4096。
- v3/v4 `vendor_boot.img` 的 `header_size` 必须分别为 2112/2128，页大小
  必须是 2048 到 65536 之间的 2 的幂且能容纳头部。
- v4 `vendor_ramdisk_table_size` 必须精确等于
  `entry_num * entry_size`，`entry_size` 至少为 108。
- 非空 DTB 必须提供非零 `dtb_addr`。
- 所有页对齐填充必须为零；声明总尺寸之后只允许全零填充，任何非零字节都会
  作为隐藏载荷拒绝。
- `bootconfig` 的 12 字节魔数位于节区最后 12 字节，长度和校验和字段紧邻其前。

## 测试

`tests/audit_tests.cpp` 构造完整原始二进制夹具，覆盖：

- 合法 `boot.img` v4 与 `vendor_boot.img` v4 全量审计；
- v3 兼容布局；
- Ramdisk 表区间重叠与尺寸总和失配；
- bootconfig 校验和及长度篡改；
- `cmdline`/bootconfig 的 SELinux、verity、`init=`、`nokaslr` 注入；
- 安全补丁级别回滚；
- 页内隐藏载荷与声明总页之后的 Non-zero 尾部载荷；
- 非法头部尺寸和非法控制字符。
