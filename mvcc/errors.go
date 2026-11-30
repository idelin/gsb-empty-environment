package mvcc

import "errors"

// 包级哨兵错误。
var (
	// ErrCompacted 请求的版本已经被压缩回收。
	ErrCompacted = errors.New("mvcc: required revision has been compacted")
	// ErrFutureRev 请求的版本大于当前最新版本。
	ErrFutureRev = errors.New("mvcc: required revision is a future revision")
	// ErrRevisionNotFound 索引中找不到满足条件的版本。
	ErrRevisionNotFound = errors.New("mvcc: revision not found")
	// ErrLeaseNotFound 租约不存在或已经过期回收。
	ErrLeaseNotFound = errors.New("mvcc: lease not found")
	// ErrInvalidTTL 租约 TTL 参数非法。
	ErrInvalidTTL = errors.New("mvcc: invalid lease ttl")
	// ErrInvalidOp 事务操作非法。
	ErrInvalidOp = errors.New("mvcc: invalid transaction operation")
	// ErrEmptyKey 键不能为空。
	ErrEmptyKey = errors.New("mvcc: key must not be empty")
)
