为持续交付平台实现可导入的 Go 金丝雀渐进发布与自动指标判定控制器包（零外部依赖）。控制器按声明式阶段表（如 1% -> 5% -> 25% -> 50% -> 100%，每阶段含预热期 warmup、最小观测时长与最小样本数）驱动流量权重切换状态机（Initializing、Warming、Analyzing、Promoting、Paused、RollingBack、Aborted、Completed）。在每个 Analyzing 窗口结束时，对 Baseline 与 Canary 两组对照组的延迟分布样本与错误率执行统计检验：延迟指标采用精确/正态近似 Mann-Whitney U 单侧检验（正确处理大量并列值 tie correction），错误率采用双样本比例 Z 检验或精确上界对比，并支持多指标加权综合判定（任一硬性护栏指标失败即立即触发回滚，软性指标累计连续失败达阈值触发回滚或暂停人工介入）。需防止样本量不足时误判通过（继续延长观察直至达标或超时转 Paused），且在回滚触发瞬间原子将金丝雀权重归零并锁定拒绝后续过期窗口的推进事件。通过确定性统计测试验证 tie correction 精度、退化同分布不误杀、注入微小延迟退化及时拦截及状态机幂等性。

## 实现：`canary` 包（仅标准库）

导入路径 `prescreen.local/ps-521836a3fe/canary`，无任何外部依赖。

- `canary/types.go`：状态枚举、声明式 `Stage`/`MetricSpec`/`Config`、可注入 `Clock` 与 `WeightApplier`、配置校验与默认值。
- `canary/stats.go`：Mann-Whitney U 单侧检验（平均秩、tie correction 方差修正；N<=30 时秩和动态规划精确枚举，否则正态近似）；错误率双样本比例 Z 检验与超几何精确上界（Fisher greater，lgamma 数值稳定实现）。
- `canary/analyzer.go`：样本分组、逐指标检验、硬/软指标与加权综合判定、空队列不可通过保护。
- `canary/controller.go`、`canary/decision.go`：八态状态机、warmup 样本隔离、窗口延期/超时暂停、连续失败计数、回滚瞬间零权重加锁、过期/乱序事件拒绝、事件日志与快照。
- `canary/*_test.go`：确定性测试（固定种子与虚拟时钟），覆盖 tie correction 手算精度、完全并列退化 p=1、同分布误杀率、0.4σ 微小退化检出率、硬护栏原子回滚锁定、样本不足延期→超时 Paused→Resume、软指标连续失败暂停/回滚、加权综合、Tick 幂等与陈旧窗口拒绝、重放确定性。

### 快速验证

```sh
go test ./... -race -count=2
go vet ./...
```
