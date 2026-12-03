虚拟化监控程序（VMM）与用户态 vhost 后端模拟 Virtio 1.2 设备时，直接读取不可信客户机填充在共享内存的 Virtqueue 描述符环。恶意驱动可借此发起 DoS 或越界 DMA 逃逸：在 Split 队列置位 `VRING_DESC_F_NEXT` 令描述符成环或超 `queue_size`；在 `VRING_DESC_F_INDIRECT` 间接表内再次置位 `INDIRECT` 嵌套逃逸，或伪造非 16 字节倍数间接表长；在 Packed 队列伪造 `AVAIL`/`USED` 环绕位；或提交越界客户机物理地址（GPA）、`addr + len` 64 位回绕及设备可读段排在可写段之后的违规链。面向该虚拟化宿主编写无第三方依赖的 C++17 描述符核验与 DMA 防御库，供设备后端直接调用。

核心检测规则：
1. **GPA 布局与队列几何**：调用方注入合法 GPA 区间表（含读写权限与读回调）；校验 Split `queue_size` 为 `<= 32768` 的 2 的幂，Descriptor/Available/Used 三区落于合法 GPA、16/2/4 字节对齐且互不重叠；校验 Packed `queue_size(1..32768)` 及事件抑制区边界。
2. **Split 环路、Indirect 嵌套与读写序**：校验 `avail_idx - last_avail_idx <= queue_size` 与链头索引 `< queue_size`；沿 `NEXT(0x1)` 用位图防重入阻断成环；遇 `INDIRECT(0x4)` 禁同时带 `NEXT`/`WRITE`、校验 `len > 0` 为 16 倍数且 `len / 16 <= queue_size`、间接表位于可读 GPA，展开内部时严禁再出现 `INDIRECT`；逐段校验 `addr + len` 无 64 位溢出、落于授权 GPA（写段具写权），且全部设备可读段严格先于可写段。
3. **Packed 环绕位校验**：解码 16 字节 Packed 描述符，据 `driver_wrap_counter` 核验 `AVAIL == wrap && USED != wrap`，拦截半同步错位，并执行同等防环、禁嵌套、读写序与 GPA 审计。

公开 `GpaMemoryMap`、`VirtqueuePolicy`、`SplitQueueGuard`、`PackedQueueGuard` 接口，附 CMake 配置与测试，覆盖合法链及 NEXT 环、双层 Indirect、读写倒置、GPA 回绕和 Packed 环绕位伪造用例。
