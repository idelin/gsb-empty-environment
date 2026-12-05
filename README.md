车载 ECU 诊断通信宿主在基于 ISO 14229-1 UDS（Unified Diagnostic Services）处理外部诊断仪发来的刷写与参数改写请求时，必须防御攻击者绕过诊断会话前置条件、利用重复请求种子（RequestSeed）重置尝试计数器、跨安全等级混用未消费种子，或在会话超时切换后残留高特权状态。请为该 C++17 车载诊断宿主编写可嵌入的 UDS 安全访问与会话权限状态机库。

诊断服务与状态建模：完整解析并仲裁三类核心服务 PDU：1）`0x10 DiagnosticSessionControl`（默认会话 `0x01`、编程会话 `0x02`、扩展诊断会话 `0x03`）及 `0x3E TesterPresent` 保活定时器（`S3Server`）；2）`0x27 SecurityAccess`（奇数子功能 `requestSeed` 与对应偶数 `sendKey = subFunc + 1`，支持多级安全域与防抑制正响应位 `0x80` 解析）；3）`0x29 Authentication`（双向挑战-响应证书/对称证明子功能，密码学验签由宿主回调注入）以及受保护业务服务（如 `0x2E WriteDataByIdentifier`、`0x31 RoutineControl`、`0x34 RequestDownload`）的会话与安全等级准入矩阵。

安全不变量与异常拦截：1）种子单次消费与等级绑定：在收到有效 `requestSeed(L)` 后生成高熵挑战并绑定安全等级 `L` 与当前诊断会话；若未提交 `sendKey(L+1)` 就收到错误等级的 `sendKey`、未先请求种子直接发 `sendKey`，返回标准否定响应码 `NRC 0x24 (requestSequenceError)` 并作废在途种子；若重复对已解锁等级请求种子，按规范返回全零种子且不改变锁定状态；2）防暴力破解延迟与持久化计数：维护每安全域独立失败计数器与单调时钟延迟计时器（`delayTimer`）；失败次数达到阈值后进入锁定态，期间任何 `requestSeed` 或 `sendKey` 均返回 `NRC 0x37 (requiredTimeDelayNotExpired)`，禁止通过反复发送 `0x10` 切换会话或重复 `requestSeed` 清零失败计数或缩短冷却时间；3）会话降级与超时自动锁闭：当 `S3Server` 超时回退至默认会话 `0x01` 或显式切换至另一诊断会话时，必须立即清除所有已解锁安全等级、在途种子与 `0x29` 认证上下文，防止权限跨会话残留；4）报文长度与保留子功能校验：严格检查 PDU 字节长度、保留值及肯定/否定响应码（`0x12`/`0x13`/`0x33`/`0x35`/`0x36`/`0x37`）的优先级顺序。

代码仅用 C++17 标准库完成，零外部依赖，支持 macOS 下无告警编译，自包含单元测试需覆盖多级解锁与全零种子语义、失败超限锁定与会话切换防绕过、`S3Server` 超时清权、跨等级错序请求及 `NRC` 优先级判定。
