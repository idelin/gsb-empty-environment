// Package ociaudit 提供 OCI Image Layout 归档的离线完整性与解包安全审计。
//
// 入口函数 Audit 接收一个 OCI Image Layout 根目录（包含 oci-layout、
// index.json 与 blobs/sha256/...），依次执行：
//
//   - oci-layout 版本钉扎（仅接受 1.0.0）；
//   - index.json / Image Manifest / Image Config 严格 JSON 解析，
//     拒绝重复键、未知字段与白名单之外的 mediaType；
//   - 全部 Descriptor 的 sha256 算法钉扎、blob 实际摘要与声明 size 比对；
//   - 逐层 tar 虚拟解包，实时拦截绝对路径、".." 穿越、设备节点、
//     危险硬链接与跨层符号链接置换（Symlink Swap）写入；
//   - OCI 单文件 whiteout（.wh.<name>）与目录不透明标记（.wh..wh..opq）
//     的严格形态校验与层间遮蔽；
//   - 最终合并视图的 SUID/SGID 与 Image Config 非 root 用户基线检查。
//
// 完整性与解包安全违例以 *Violation 错误返回，调用方可通过 errors.As
// 取出 ViolationCode 做分类；基线类问题（SUID/SGID、root 用户）记录在
// AuditReport.Findings 中。包仅依赖 Go 标准库。
package ociaudit
