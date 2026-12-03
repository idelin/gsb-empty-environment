// Package scaling 实现事件驱动自动扩缩（KEDA ScaledObject / ScaledJob 风格）
// 的多路 Scaler 指标聚合、弹性触发裁决与缩放状态机，仅依赖 Go 标准库。
//
// 裁决模型：
//
//   - 每个异构 Scaler 每次轮询返回一个 Sample：布尔字段 IsActive 表示激活相位，
//     是“是否允许 Scale-to-Zero”的唯一相位依据；Value/TargetValue 用于
//     ceil(Value/TargetValue) 的期望副本数计算。两条通道严格分离，互不替代。
//   - Aggregate 对多路结果做“任一采纳信号 Active 即整体 Active”的相位裁决，
//     以及“各 Scaler 期望副本取最大值”的数值裁决；采样错误（Error 相位）按
//     FallbackPolicy（ignore / max）回退。
//   - Machine 是带冷却与防抖记忆的状态机：0 副本由 Active 信号冷启动到
//     IdleReplicaCount/MinReplicaCount 基线；只有全部有效 Scaler 连续处于
//     Inactive 且越过 CooldownPeriod 截止点后才允许缩回 0；缩容还受单轮步幅
//     钳位 MaxScaleDownStep 与向零速率 ScaleDownRate 治理。
//   - PlanScaledJobs 为 ScaledJob 计算单轮应新起跑的 Job 数，扣除集群正在
//     Running（以及已创建 Pending）的作业所占用的并行配额，避免重复过量起跑。
//
// 所有时间均通过 ReconcileInput.Now 注入，便于在测试中精确验证冷却窗边界与
// 防震荡行为；生产调度循环可传入 time.Now() 并按 PollingInterval 节拍驱动。
package scaling
