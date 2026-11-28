物联网固件与容器只读根文件系统入库扫描器需要在不挂载镜像的前提下，直接对原始二进制 SquashFS 4.0 镜像执行安全审计，防止恶意镜像通过超级块表偏移重叠、损坏的元数据块压缩头、符号链接路径穿越根目录、SUID/SGID 提权文件或非法块/字符设备节点危及宿主机。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **96 字节 SquashFS 4.0 Superblock 严格解析与表布局防重叠校验**：解析小端魔数 `hsqs`（`0x73717368`）、`inodes`、`block_size`（必须为 4KB–1MB 的 2 的幂次且与 `block_log` 一致）、`s_major == 4`、`s_minor == 0`、`bytes_used`（不得超过实际镜像大小）、`root_inode` 引用以及 `id_table_start`、`xattr_id_table_start`、`inode_table_start`、`directory_table_start`、`fragment_table_start`、`export_table_start`；校验各非空表偏移严格有序且不越界、`bytes_used` 尾部后若夹带超长未声明尾部载荷需报 Polyglot 走私告警。
2. **非压缩元数据块解析、Inode/Directory 树遍历与环路检测**：支持解析 SquashFS 元数据块（2 字节头最高位 `0x8000` 标记未压缩块、低 15 位长度 <= 8192 字节，拒绝越界或跨镜像读取；对压缩块记录可识别状态并拒绝非法压缩 ID 与伪造超长元数据引用），递归遍历根目录起点的 Basic/Extended Directory、Regular File、Symlink、Block/Char Device、FIFO/Socket 等全部 Inode 类型；使用访问集合严格阻断目录硬链接/指向祖先 Inode 造成的目录树环路 DoS，并校验目录条目名不含 `/`、`..` 或嵌入 NUL 字节。
3. **安全策略违例审计**：对整棵文件系统树执行安全扫描并返回完整路径与 Inode 定位：(a) 符号链接目标经词法归约后逃逸出镜像根目录或指向宿主机敏感路径（如 `/etc/shadow`、`/proc/self`）；(b) 存在非白名单的 SUID（`04000`）/ SGID（`02000`）可执行文件；(c) 镜像中包含任意块设备或字符设备节点（`S_IFBLK`/`S_IFCHR`）；(d) 文件数据块起始偏移与块大小列表之和发生 64 位溢出或覆盖超级块/元数据表区。

交付头文件、源码、构建配置与单元测试，覆盖合法 SquashFS 4.0 镜像构造与遍历、超级块 `block_size`/`block_log` 失配、目录树环路攻击、符号链接根目录逃逸、目录条目含 `../` 注入、隐藏设备节点与 SUID 文件及尾部 Polyglot 走私检测等测试场景。
