package mvcc

// Revision 是二元 64 位单调版本号。
//
// Main 标识一次事务（一次 Put/Delete/DeleteRange/Txn 提交），同一事务内
// 对不同键的多次修改共享同一个 Main，并通过递增的 Sub 区分先后顺序。
type Revision struct {
	Main int64
	Sub  int64
}

// GreaterThan 判断 a 是否严格大于 b，先比较 Main 再比较 Sub。
func (a Revision) GreaterThan(b Revision) bool {
	if a.Main != b.Main {
		return a.Main > b.Main
	}
	return a.Sub > b.Sub
}

// LessThan 判断 a 是否严格小于 b。
func (a Revision) LessThan(b Revision) bool {
	if a.Main != b.Main {
		return a.Main < b.Main
	}
	return a.Sub < b.Sub
}

// Equals 判断两个二元版本号是否完全相等。
func (a Revision) Equals(b Revision) bool {
	return a.Main == b.Main && a.Sub == b.Sub
}

// Header 随响应返回引擎当前版本水位。
type Header struct {
	// Revision 引擎当前最新事务版本（Main）。
	Revision int64
	// CompactRevision 已完成压缩的水位版本。
	CompactRevision int64
}
