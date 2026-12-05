# 任务原始说明

嵌入式键值存储安全网关在只读映射外来 LMDB（data.mdb）库文件前，调用可导入的
纯 C++17 静态漏洞检测库（仅用标准库，无外部依赖）执行解析前内存安全审计。
检测器解析双元页 MDB_meta（魔数 0xBEEFC0DE、2 的幂页尺寸 mm_psize、
64 位事务号 mm_txnid、mm_last_pg 及 FREE_DBI、MAIN_DBI 根页），遍历
MDB_page（mp_pgno、P_BRANCH/P_LEAF/P_OVERFLOW/P_SUBP、mp_lower、mp_upper、
mp_ptrs）与 MDB_node（F_BIGDATA、F_SUBDATA）。针对畸形镜像，引擎捕获
pgno 乘 mm_psize 的 64 位无符号回绕与越界读、槽位越界或节点重叠、分支及子库
与溢出页环路、MAIN_DBI 与 FREE_DBI 共享物理页号的别名冲突、溢出区覆盖存活页
及树深超限炸弹，放行合规文件并回报违规页号与偏移。含源码、CMake 与双类样本测试。
