# lmdb_audit — LMDB `data.mdb` 解析前内存安全审计库

嵌入式键值存储安全网关在**只读映射外来 LMDB（`data.mdb`）之前**，调用本库对镜像做
纯解析期静态漏洞检测。库为**可导入的纯 C++17 静态库**，**只使用 C++ 标准库**，
无任何外部依赖；所有读取均有边界检查与 64 位运算校验，面对畸形镜像只产出
`Finding`（违规码 + 页号 + 文件偏移 + 说明），不会越界读或崩溃。

设计与字节布局依据 LMDB 0.9 稳定磁盘格式（`MDB_meta`/`MDB_page`/`MDB_node`/
`MDB_db`，魔数 `0xBEEFC0DE`、页/节点/标志常量与上游一致），详见
[`docs/FORMAT.md`](docs/FORMAT.md)；任务原始说明见 [`docs/task-brief.md`](docs/task-brief.md)。

## 检测覆盖

- 双元页 `MDB_meta`：魔数 `0xBEEFC0DE`、2 的幂 `mm_psize`、u64 `mm_txnid`、
  `mm_last_pg`、`FREE_DBI`/`MAIN_DBI` 根页；双元页分别校验并按事务号选活动快照。
- 页遍历 `MDB_page`：`mp_pgno` 一致性、`P_BRANCH/P_LEAF/P_OVERFLOW/P_SUBP/P_LEAF2`、
  `mp_lower/mp_upper` 几何、`mp_ptrs` 槽位；节点 `MDB_node` 的 `mn_lo/mn_hi/
  mn_flags/mn_ksize` 与 `F_BIGDATA/F_SUBDATA/F_DUPDATA`。
- 畸形镜像攻击面：
  - `pgno * mm_psize` 的 **u64 无符号回绕**（checked multiply）与**越界读**；
  - **槽位越界**、节点头/体越界、**节点区间重叠**、槽表几何非法；
  - **分支环、子库环、溢出链环**（带 visited/深度预算的图遍历）；
  - **MAIN_DBI 与 FREE_DBI 共享根页**及跨树物理页别名冲突；
  - **溢出区覆盖存活树页/元页**、`F_BIGDATA` 目标类型混淆；
  - `md_depth` 巨型值与超长分支链构成的**树深炸弹**、页数遍历预算。
- 合规文件放行（`passed()==true`，CLI 退出 0）；违规逐条回报**违规页号与绝对偏移**。

## 目录结构

```
include/lmdb_audit/      公共 API：lmdb_audit.h / audit_result.h / lmdb_format.h
src/engine.h, engine.cpp 元数据解析、图遍历、全部检测器、audit_bytes/audit_file
src/report.cpp           文本与 JSON 报告
src/cli_main.cpp         lmdb-audit 命令行
tools/sample_factory.h   双类样本统一构造器（生成器与测试共用）
tools/make_samples.cpp   lmdb-make-samples 样本生成器
tests/test_lmdb_audit.cpp 零依赖测试 harness（136 项断言，含样本清单）
tests/cli_smoke.sh        CLI 端到端冒烟（CTest）
tests/fuzz_harness.cpp    随机变异压力 harness（手动/sanitizer 用）
samples/benign/           2 个合规样本（4KiB 含子库+溢出链；8KiB 分支树）
samples/malicious/        13 个针对性畸形样本
docs/FORMAT.md            字节布局、违规码、偏移语义、样本对照表
CMakeLists.txt            静态库 + CLI + 样本工具 + 测试/CTest + 安装规则
```

## 构建与测试

需要 C++17 编译器与 CMake ≥ 3.16（开发环境使用 Apple Clang 21 + CMake 4.2 验证）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

重新生成样本语料（已随仓库提供，生成字节可复现）：

```sh
cmake --build build --target generate-samples
# 或直接：build/lmdb-make-samples samples
```

> macOS 沙箱/CI 若 `xcode-select` 未配置，`/usr/bin/ar` 是会失败的 shim；
> 根 `CMakeLists.txt` 会自动优先使用 `/Library/Developer/CommandLineTools/usr/bin`
> 下的真实 `ar/ranlib`（Linux/正常 Xcode 环境下为空操作）。

## 命令行用法

```sh
build/lmdb-audit [--json] [--max-depth N] [--max-file-mb N] [--max-pages N] \
                 [--no-warnings] <data.mdb>
```

退出码：`0` 审计通过；`1` 发现违规；`2` 用法错误或文件不可读。

示例（别名冲突样本）：

```text
$ build/lmdb-audit samples/malicious/db_alias.mdb
LMDB audit: samples/malicious/db_alias.mdb
  layout=lmdb09 psize=4096 active_meta=1 txnid=9
  roots: FREE_DBI=2 MAIN_DBI=2
VERDICT: FAIL — 1 error(s), 0 warning(s)
  [ERROR] DB_ALIAS_FREE_MAIN page=2 offset=4168 (0x1048): MAIN_DBI and FREE_DBI
          share physical root page 2 (alias conflict; ...)
```

`--json` 输出机器可读报告（`passed`、`stats`、`findings[{code,severity,page,offset,message}]`）。

## 作为可导入库使用

```cpp
#include <lmdb_audit/lmdb_audit.h>
using namespace lmdb_audit;

AuditOptions options;          // 可选：max_tree_depth / max_pages_visited / ...
AuditReport report = audit_file("/path/to/data.mdb", options);
if (!report.load_ok) { /* IO/超限，按运维错误处理 */ }
if (report.passed()) {
    // 安全：可以只读映射该文件
} else {
    for (const Finding& f : report.findings) {
        // f.code / f.page / f.offset / f.message
    }
    // 或 report.to_json() / report.to_text()
}

// 也可直接审计已读入内存的镜像（网关先读缓冲再审计时使用）：
// AuditReport r2 = audit_bytes(data.data(), data.size());
```

CMake 消费者链接 `lmdb_audit` 目标（`target_link_libraries(app PRIVATE lmdb_audit)`）
即可获得 `include/` 公共头；`cmake --install` 会安装头文件与 `liblmdb_audit.a`。

## 双类样本与测试

- **合规类** `samples/benign/`：`clean_kv_4k.mdb`（双元页、MAIN/FREE 树、
  `F_SUBDATA` 子库、两页 `F_BIGDATA` 溢出链）与 `clean_kv_8k_branch.mdb`
  （8 KiB 页、`P_BRANCH` 扇出到两个叶页），审计必须零发现。
- **恶意类** `samples/malicious/`：分别覆盖坏魔数、坏页尺寸、乘法回绕、越界页、
  槽位越界、节点重叠、分支环、子库环、溢出环、DB 别名、溢出覆盖存活页、
  结构树深链炸弹、元数据深度炸弹；测试逐条断言违规码、页号与精确偏移。
- `ctest` 包含 `lmdb_audit_tests`（136 项检查）与 `cli_smoke`（全部样本的
  CLI 退出码/JSON 契约）。
- 健壮性验证：ASan+UBSan 构建下测试全绿；`tests/fuzz_harness.cpp` 对 15 个
  样本做 30 万次随机/变异输入审计，无内存错误或未定义行为。

完整的字节偏移表、违规码语义与样本期望值见 [`docs/FORMAT.md`](docs/FORMAT.md)。
