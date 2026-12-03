# ARINC 653 配置核验库 `arinc653_verify`

> **原始任务描述**
>
> ARINC 653 航电标准通过静态时间窗调度表与严格的内存空间分区配置，确保不同安全关键等级的应用在共享计算平台上互不干扰。系统在跨分区通信时借助单向采样端口与队列端口强制实施数据流隔离，并依赖分层健康监控表在发生越界或超时故障时执行确定性恢复。该能力以可嵌入 C++17 配置核验库交付并接入航电集成构建与分区加载服务调用，在部署前阻断分区重叠与级联失效。

本仓库交付一个**零第三方依赖、可嵌入的 C++17 ARINC 653 配置核验库**，外加命令行核验工具、分区加载服务门禁、CMake/CTest 集成、示例配置与完整测试。核验全部在部署前静态完成：发现 `Error` 即拒绝部署，从构建与加载两条链路阻断分区重叠与级联失效。

## 能力总览

- **内存空间分区核验**：平台物理内存区间、分区多段内存的包含关系、跨分区/分区内重叠（空间隔离不变量）、`u64` 地址溢出、基址/大小对齐。
- **静态时间窗调度表核验**：主时间帧时长、窗口边界与帧溢出、窗口两两重叠（时间隔离不变量）、未知分区引用、零时长、每个分区必须至少拥有一个窗口、帧利用率提示。
- **单向端口与数据流隔离**：采样端口（单源、多宿、最新值、刷新/有效超时）与队列端口（队列深度、最大消息）的端点完整性、自环、重复目标、容量合法性，以及跨安全关键等级信息流策略（报告/严格阻断）。
- **分层健康监控（HM）核验**：模块级 + 分区级 HM 表；对每分区的**越界（memory_violation）**与**超时（deadline_miss）**、每端口的 **port_timeout** 做覆盖性检查；校验恢复动作合法性、`escalates_to` 引用完整性与升级链无环、安全故障不得被 `ignore` 吞掉。
- **级联失效分析**：构建端口生产者→消费者依赖图，解析生产者故障在 HM 升级链末端的确定性恢复姿态；当生产者被重启/停止而消费端口缺少确定性超时恢复时，报 `CASCADE_UNPROTECTED_FLOW` / `CASCADE_TIMEOUT_IGNORED`；并对跨单向端口的循环依赖给出 `DATA_FLOW_CYCLE` 提示。
- **三种接入方式**：C++ 库 API（`arinc653::validate` / `PartitionLoadingService`）、CLI（`a653-validate`，文本/JSON）、CMake 构建期门禁（`arinc653_validate_config()` 与 CTest）。

## 目录结构

```
include/arinc653/        公共头文件（类型模型、JSON、报告、校验器、加载服务）
  arinc653.hpp          伞头文件
src/                     库实现（JSON 解析、配置装载、五个核验引擎、编排、加载服务）
  detail/checks.hpp      引擎内部共享接口/几何与 HM 解析助手
tools/a653_validate.cpp  CLI 核验工具
examples/
  loader_service_example.cpp   分区加载服务集成示例
  configs/               valid_system.json 与 5 个定向故障样本 + 语法错误样本
tests/test_arinc653.cpp  无外部框架的单元测试（10 组 / 58 项断言）
cmake/Arinc653Build.cmake     下游构建期核验函数
cmake/Arinc653Config.cmake.in find_package 包配置模板
CMakeLists.txt           库 / CLI / 示例 / 测试 / 安装导出 / 构建期门禁
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（AppleClang / Clang / GCC 均可）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

预期结果：库、`a653_validate`、`arinc653_loader_example`、`arinc653_unit_tests` 全部构建成功；编译开启 `-Wall -Wextra -Wpedantic` 且零警告；`ctest` 12/12 通过，单元测试 `58 checks, 0 failure(s)`。构建过程中根 CMake 已对 `examples/configs/valid_system.json` 自动执行一次核验门禁（ALL 自定义目标 `arinc653_verify_valid_sample`）。

> macOS 镜像说明：若 `/usr/bin/ar`、`/usr/bin/ranlib` 是未注册 Command Line Tools 的 xcode 垫片（直接运行会报 `xcode-select: error`），根 `CMakeLists.txt` 会在 Apple 平台自动优先选用 `/Library/Developer/CommandLineTools/usr/bin/ar`；也可显式传 `-DCMAKE_AR=/path/to/ar -DCMAKE_RANLIB=/path/to/ranlib`。

### 安装与下游嵌入

```bash
cmake --install build --prefix /opt/arinc653-verify
```

下游 CMake 工程：

```cmake
find_package(Arinc653 REQUIRED)
add_executable(my_partition_loader main.cpp)
target_link_libraries(my_partition_loader PRIVATE arinc653::verify)
```

也可以直接 `add_subdirectory(<本仓库路径>)` 后链接 `arinc653::verify`，或只把 `include/` 与 `src/` 纳入目标编译。库不依赖任何第三方组件，自带 JSON 解析器。

## CLI 使用

```bash
# 核验合法系统配置（退出码 0）
./build/a653_validate examples/configs/valid_system.json

# 机器可读报告
./build/a653_validate --format json examples/configs/bad_cascade.json

# 严格关键级流策略 + 警告即失败（用于 CI 门禁）
./build/a653_validate --strict-flow --warnings-as-errors config.json

# 核验并模拟分区加载服务（打印确定性装载轨迹）
./build/a653_validate --simulate-load examples/configs/valid_system.json

# 一次核验多个配置
./build/a653_validate file1.json file2.json
```

退出码约定：`0` 配置通过门禁；`1` 存在阻断性 `Error`（或启用 `--warnings-as-errors` 后存在警告）；`2` 用法错误、文件无法读取或 JSON 语法错误。

级联失效样本 `examples/configs/bad_cascade.json` 的输出（节选）：

```text
[ERROR] HM_COVERAGE_MISSING: No hierarchical health-monitor rule covers port timeout on sampling port for entity 'PORT_UP_DOWN' ...
[ERROR] CASCADE_UNPROTECTED_FLOW: Failure of producer partition 'P_UP' (recovery restarts/stops it) propagates through port 'PORT_UP_DOWN' to consumer 'P_DOWN' with no port_timeout health-monitor rule; the timeout can cascade into a secondary failure
Summary: 2 error(s), 0 warning(s), 2 info finding(s); deployment blocked by verification gate.
```

样本矩阵：

| 配置文件 | 预期触发的核心诊断码 |
| --- | --- |
| `valid_system.json` | 无 Error（含跨等级流 Warning 与循环依赖 Info 演示） |
| `bad_memory_overlap.json` | `PARTITION_MEMORY_OVERLAP` |
| `bad_schedule.json` | `WINDOW_OVERLAP`、`WINDOW_OUTSIDE_FRAME` |
| `bad_ports.json` | `PORT_UNKNOWN_DESTINATION`、`PORT_SELF_LOOP`、`PORT_INVALID_MAX_MESSAGE_SIZE`、`QUEUE_INVALID_CAPACITY` |
| `bad_hm.json` | `HM_ESCALATION_CYCLE`、`HM_ESCALATION_UNKNOWN_TARGET`、`HM_ACTION_IGNORES_FAULT`、`HM_COVERAGE_MISSING`、`CASCADE_UNPROTECTED_FLOW` |
| `bad_cascade.json` | `CASCADE_UNPROTECTED_FLOW`、`HM_COVERAGE_MISSING` |
| `bad_syntax.json` | `CONFIG_PARSE_ERROR`（CLI 退出码 2） |

## 配置文件格式

配置为 JSON（`schema` 固定为 `arinc653-config/1`）。地址与大小字段既可以是十进制整数，也可以是 `"0x..."` 十六进制字符串或带 `K/M/G/T`（二进制倍率）后缀的字面量，例如 `"base": "0x01000000"`、`"size": "4M"`。

```json
{
  "schema": "arinc653-config/1",
  "platform": {
    "name": "IMA-MODULE-A",
    "alignment": 4096,
    "memory": [ { "id": "RAM_MAIN", "kind": "ram", "base": "0x00000000", "size": "4G" } ]
  },
  "partitions": [
    { "id": "P_FMS", "name": "FlightManagement", "criticality": "DAL_B",
      "memory": [ { "id": "FMS_DATA", "base": "0x01000000", "size": "4M" } ] }
  ],
  "schedule": {
    "major_frame_us": 20000,
    "windows": [
      { "id": "W_FMS_1", "partition": "P_FMS", "start_us": 0, "duration_us": 6000 }
    ]
  },
  "ports": [
    { "id": "PORT_AIR_FMS", "kind": "sampling",
      "source": "P_AIR", "destinations": ["P_FMS"],
      "max_message_size": 256, "refresh_period_us": 20000,
      "validity_timeout_us": 60000 },
    { "id": "PORT_CMD_Q", "kind": "queuing",
      "source": "P_DISP", "destinations": ["P_FMS"],
      "max_message_size": 128, "queue_capacity": 16,
      "receive_timeout_us": 100000 }
  ],
  "health_monitor": {
    "module": [
      { "id": "MOD_MEM", "event": "memory_violation", "target": "*", "action": "restart_module" }
    ],
    "partitions": {
      "P_FMS": [
        { "id": "FMS_MEM", "event": "memory_violation", "target": "P_FMS",
          "action": "restart_partition", "escalates_to": "MOD_MEM" }
      ]
    }
  }
}
```

枚举取值（大小写/下划线/连字符不敏感）：

- `criticality`：`NON_SAFETY`、`DAL_E`、`DAL_D`、`DAL_C`、`DAL_B`、`DAL_A`（也接受 `A..E`、`0..5`、`level1..5`）。
- 端口 `kind`：`sampling` / `queuing`。
- HM `event`：`memory_violation`（越界）、`deadline_miss`（超时/截止期）、`port_timeout`、`partition_fault`、`process_fault`、`module_fault`。
- HM `action`：`ignore`、`log`、`restart_process`、`restart_partition`、`stop_partition`、`restart_module`、`escalate`（配合 `escalates_to` 指向规则 id）。
- 规则 `target`：分区 id、端口 id，或 `"*"` / `""` 通配。

## 库 API

```cpp
#include "arinc653/arinc653.hpp"

arinc653::ValidationOptions options;
options.criticality_flow = arinc653::CriticalityFlowPolicy::EnforceHighToLow;
// options.warnings_as_errors = true;
// options.check_cascade = false; / check_alignment = false; ...

// 直接校验内存中的配置模型（纯函数，无 I/O、无全局状态）
arinc653::SystemConfig config = /* 手工构造或 loadConfigFromText(...) */;
arinc653::ValidationReport report = arinc653::validate(config, options);

if (!arinc653::acceptedForDeployment(report, options)) {
    std::cerr << report.toText();   // 或 report.toJson()
    return 1;                       // 部署门禁阻断
}
```

JSON 一站式入口：

```cpp
arinc653::ValidationReport report = arinc653::validateJsonFile("ima_system.json", options);
// 或 arinc653::validateJsonText(jsonString, options)
```

`ValidationReport` 提供 `findings()`、`count(Severity)`、`hasCode("PARTITION_MEMORY_OVERLAP")`、`ok()`、`toText()`、`toJson()`；每条 `Finding` 含稳定 `code`、英文 `message`、JSON 风格 `path` 与相关实体 id `related`。

### 分区加载服务集成点

```cpp
arinc653::PartitionLoadingService loader(options);
arinc653::LoadOutcome outcome = loader.loadJsonFile("ima_system.json");
if (!outcome.accepted) {
    // 门禁未过：outcome.partitions 为空，加载服务必须拒绝装载
    std::cerr << outcome.report.toText();
    return;
}
for (const auto& p : outcome.partitions) {
    // p.memory / p.windows / p.sourcedPorts / p.consumedPorts / p.hmRuleIds
}
// outcome.portBindings 与 outcome.trace 给出确定性装载轨迹

try {
    loader.loadOrThrow(config);          // 拒绝时抛 arinc653::DeploymentRejected
} catch (const arinc653::DeploymentRejected& rejected) {
    rejected.report().toText();
}
```

`examples/loader_service_example.cpp` 是可编译运行的完整示例：

```bash
./build/arinc653_loader_example examples/configs/valid_system.json
```

## 接入航电集成构建

在下游集成工程中引入 `cmake/Arinc653Build.cmake` 后，可把核验变成构建期必经步骤：

```cmake
include(${CMAKE_CURRENT_LIST_DIR}/cmake/Arinc653Build.cmake)
arinc653_validate_config(
    TARGET  validate_ima_config
    CONFIG  ${CMAKE_SOURCE_DIR}/config/ima_system.json
    STRICT_FLOW
    WARNINGS_AS_ERRORS)
```

该函数生成一个依赖 `a653_validate` 的自定义目标，在构建时运行门禁；配置不合法会直接令集成构建失败。本仓库根 `CMakeLists.txt` 已用它对随仓合法样例启用了构建期核验，CTest 中也包含合法/非法样本的退出码契约测试。

## 诊断码索引

| 类别 | 诊断码 |
| --- | --- |
| 配置装载 | `CONFIG_PARSE_ERROR`、`CONFIG_ROOT_INVALID`、`CONFIG_INVALID_VALUE`、`CONFIG_INVALID_ENUM`、`CONFIG_IO_ERROR` |
| 标识符 | `PARTITION_ID_MISSING`、`PARTITION_DUPLICATE_ID`、`WINDOW_DUPLICATE_ID`、`PORT_ID_MISSING`、`PORT_DUPLICATE_ID`、`HM_RULE_ID_MISSING`、`HM_RULE_DUPLICATE_ID` |
| 内存 | `PLATFORM_MEMORY_EMPTY`、`PLATFORM_MEMORY_OVERLAP`、`MEMORY_RANGE_OVERFLOW`、`MEMORY_BASE_ALIGNMENT`、`MEMORY_SIZE_ALIGNMENT`、`PARTITION_NO_MEMORY`、`PARTITION_MEMORY_EMPTY`、`PARTITION_MEMORY_OUT_OF_PLATFORM`、`PARTITION_MEMORY_INTERNAL_OVERLAP`、`PARTITION_MEMORY_OVERLAP` |
| 调度 | `SCHEDULE_MAJOR_FRAME_INVALID`、`WINDOW_PARTITION_MISSING`、`WINDOW_UNKNOWN_PARTITION`、`WINDOW_ZERO_DURATION`、`WINDOW_RANGE_OVERFLOW`、`WINDOW_OUTSIDE_FRAME`、`WINDOW_OVERLAP`、`PARTITION_UNSCHEDULED`、`SCHEDULE_UTILIZATION` |
| 端口/流 | `PORT_INVALID_MAX_MESSAGE_SIZE`、`PORT_NO_SOURCE`、`PORT_UNKNOWN_SOURCE`、`PORT_NO_DESTINATION`、`PORT_DESTINATION_MISSING`、`PORT_UNKNOWN_DESTINATION`、`PORT_DUPLICATE_DESTINATION`、`PORT_SELF_LOOP`、`QUEUE_INVALID_CAPACITY`、`PORT_TIMEOUT_SHORTER_THAN_REFRESH`、`CROSS_CRITICALITY_FLOW`、`CRITICALITY_FLOW_VIOLATION` |
| 健康监控 | `HM_ESCALATION_MISSING_TARGET`、`HM_ESCALATION_UNKNOWN_TARGET`、`HM_ESCALATION_CYCLE`、`HM_COVERAGE_MISSING`、`HM_ACTION_IGNORES_FAULT` |
| 级联 | `CASCADE_UNPROTECTED_FLOW`、`CASCADE_TIMEOUT_IGNORED`、`DATA_FLOW_CYCLE` |

`Severity::Error` 阻断部署；`Warning` 为咨询/策略提示（可用 `--warnings-as-errors` 或 `ValidationOptions::warnings_as_errors` 升级为阻断）；`Info` 仅用于可观测性（如利用率、跨等级流、循环依赖）。

## 设计边界

- 本库是**配置期核验器**，不链接、不调用任何 ARINC 653 RTOS 服务；它在集成构建与分区加载之前对配置表做确定性静态判定。
- 所有判定为纯函数式、确定性、无随机、无网络、无文件系统副作用（文件 I/O 仅存在于 CLI/便捷入口），适合嵌入式工具链与 CI。
- 诊断码是稳定契约，可被上层集成脚本、加载服务与测试直接断言；中文需求场景下的领域语义与本 README 一一对应。
