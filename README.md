为 IBM POWER Protected Execution Facility 虚拟化安全监视器实现可嵌入的 C++17 状态机库（仅依赖标准库），用来裁决安全虚拟机（SVM）与宿主机之间的物理页帧归属。每个 64 KiB 客户机物理页维护状态（Normal、SecurePrivate、Shared、PagingOut、Pinned）、所属 SVM 的 LPID、宿主机真实页帧号与加密单调纪元号。该库处理 Ultravisor 关键超调用：进入安全模式（ESM）时将已登记私有页转为加密归属；H_SVM_PAGE_IN 与 H_SVM_PAGE_OUT 须核验页帧未被共享或钉住，迁出时绑定当前纪元与认证摘要，迁回时若摘要不匹配、纪元回退或跨 LPID 复用旧密文则立即拒绝并标记异常；UV_SHARE_PAGE 仅允许由目标 SVM 显式发起且先清零私有内容，UV_UNSHARE_PAGE 须在宿主机解除映射后方能恢复私有状态，拦截宿主机越权映射私有页、双重挂载同一物理帧与并发迁出竞态。交付供虚拟机监控器调用的头文件、实现与覆盖上述攻击及状态迁移的单元测试。

## 实现与验证

完整设计、API 映射、构建命令和威胁覆盖见 `docs/PEF_PAGE_OWNERSHIP.md`。

快速验证：

```sh
cmake -S . -B "$TMPDIR/pef-build" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$TMPDIR/pef-build" --parallel 4
ctest --test-dir "$TMPDIR/pef-build" --output-on-failure
```
