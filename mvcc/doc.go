// Package mvcc 实现零外部依赖的内存分布式键值存储核心 MVCC 引擎。
//
// 核心模型：
//   - Revision 为 (Main, Sub) 二元 64 位单调版本号；一次事务共享 Main，
//     事务内每次修改递增 Sub。
//   - treeIndex 基于零依赖内存 B 树维护每个键的多代 Generation 索引，
//     后端 backend 以 Revision 为键保存不可变版本日志与墓碑。
//   - Range 支持任意历史版本快照与区间扫描，强制压缩水位与未来版本校验。
//   - Compact 在线回收历史版本与过期墓碑，并取消滞后 Watcher。
//   - watchHub 区分 synced 实时组与 unsynced 追赶组，支持单键/区间 Watch、
//     任意 startRev 历史回放及不丢不重的实时流切换。
//   - leaseManager 维护 TTL 租约，到期或主动 Revoke 时原子级联删除绑定键
//     并产生对应 DELETE Watch 事件。
//
// 该包只依赖 Go 标准库，通过 NewEngine 创建引擎，使用 Close 释放后台协程。
package mvcc
