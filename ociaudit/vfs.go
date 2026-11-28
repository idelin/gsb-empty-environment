package ociaudit

import (
	"path"
	"sort"
	"strings"
)

const maxSymlinkResolutions = 255

const (
	nodeDir     = "dir"
	nodeRegular = "regular"
	nodeSymlink = "symlink"
	nodeFifo    = "fifo"
)

// vfsNode 是虚拟合并文件系统中的一个节点。
type vfsNode struct {
	kind       string
	mode       int64
	linkTarget string // 仅 symlink 使用
	origin     int    // 首次创建该节点的层序号
	hardlinkOf string // 仅硬链接条目记录其目标
}

// virtualFS 按层模拟 OCI rootfs 的合并视图。所有路径均为相对于根的
// 正斜杠路径（无前导斜杠），节点存放在扁平 map 中。
type virtualFS struct {
	nodes map[string]*vfsNode
}

func newVirtualFS() *virtualFS {
	return &virtualFS{nodes: make(map[string]*vfsNode)}
}

// cleanVirtualPath 校验并规范化 tar 条目名。拒绝绝对路径、空路径与
// 任何 ".." 父目录穿越组件，返回无前导斜杠的干净相对路径。
func cleanVirtualPath(name, subject string) (string, error) {
	if name == "" {
		return "", violation(ViolationUnsafePath, subject, "tar entry has an empty name")
	}
	if strings.IndexByte(name, 0) >= 0 {
		return "", violationf(ViolationUnsafePath, subject, "tar entry %q contains NUL byte", name)
	}
	if strings.HasPrefix(name, "/") {
		return "", violationf(ViolationUnsafePath, subject,
			"tar entry %q is an absolute path and cannot be unpacked", name)
	}
	// Windows 盘符等同样视为绝对路径。
	if isWindowsAbs(name) {
		return "", violationf(ViolationUnsafePath, subject,
			"tar entry %q looks like an absolute windows path", name)
	}

	cleaned := path.Clean(name)
	if cleaned == "." || cleaned == "/" {
		return "", violationf(ViolationUnsafePath, subject, "tar entry %q resolves to filesystem root", name)
	}
	for _, part := range strings.Split(cleaned, "/") {
		if part == ".." {
			return "", violationf(ViolationUnsafePath, subject,
				"tar entry %q contains a parent-directory traversal component", name)
		}
	}
	return cleaned, nil
}

func isWindowsAbs(name string) bool {
	if len(name) < 3 {
		return false
	}
	drive := name[0]
	if !((drive >= 'a' && drive <= 'z') || (drive >= 'A' && drive <= 'Z')) {
		return false
	}
	return name[1] == ':' && (name[2] == '/' || name[2] == '\\')
}

// resolve 对虚拟根内的完整路径做逐组件符号链接解析（用于写入前缀、
// 硬链接目标与 whiteout 父目录判定）。任何绝对符号链接、逃出虚拟根的
// 相对链接以及符号链接循环都会被阻断。
//
// 算法维护一个“已确认目录栈 resolved”与“待消费组件栈 pending”：
// 命中符号链接时，当前组件被链接目标的组件整体替换重新解析，因此
// a -> b、b -> a 这类循环会持续消耗解析预算并最终触发上限。
func (fs *virtualFS) resolve(target, subject string) (string, error) {
	cleaned, err := cleanVirtualPath(target, subject)
	if err != nil {
		return "", err
	}

	pending := strings.Split(cleaned, "/")
	var resolved []string
	resolutions := 0

	for len(pending) > 0 {
		part := pending[0]
		pending = pending[1:]

		candidate := part
		if len(resolved) > 0 {
			candidate = strings.Join(append(append([]string{}, resolved...), part), "/")
		}
		node, ok := fs.nodes[candidate]
		if !ok || node.kind != nodeSymlink {
			resolved = append(resolved, part)
			continue
		}

		resolutions++
		if resolutions > maxSymlinkResolutions {
			return "", violationf(ViolationSymlinkEscape, subject,
				"symlink loop or resolution limit exceeded while resolving %q", target)
		}

		link := node.linkTarget
		if strings.HasPrefix(link, "/") || path.IsAbs(link) {
			return "", violationf(ViolationSymlinkEscape, subject,
				"symlink %q points to absolute host path %q", candidate, link)
		}

		linkParts := strings.Split(path.Clean(link), "/")
		// 链接目标组件优先于原剩余组件消费；采用前插保持从左到右顺序。
		var expanded []string
		for _, lp := range linkParts {
			if lp == "" || lp == "." {
				continue
			}
			if lp == ".." {
				if len(resolved) == 0 {
					return "", violationf(ViolationSymlinkEscape, subject,
						"symlink %q (%q) escapes the image root", candidate, link)
				}
				resolved = resolved[:len(resolved)-1]
				continue
			}
			expanded = append(expanded, lp)
		}
		pending = append(expanded, pending...)
	}

	result := strings.Join(resolved, "/")
	if result == "" || result == "." || result == ".." || strings.HasPrefix(result, "../") {
		return "", violationf(ViolationSymlinkEscape, subject,
			"path %q resolves outside the image root", target)
	}
	return result, nil
}

// resolveWritePrefix 在写入 p 之前解析其所有父目录组件中的符号链接。
// 返回解析后的父目录与最终组件名。父路径上任何绝对/越界符号链接都直接
// 阻断，从而拦截跨层符号链接置换写入。
func (fs *virtualFS) resolveWritePrefix(p, subject string) (string, string, error) {
	dir, base := path.Split(p)
	if dir == "" {
		return "", base, nil
	}
	parent := strings.TrimSuffix(dir, "/")
	resolvedParent, err := fs.resolve(parent, subject)
	if err != nil {
		return "", "", err
	}
	return resolvedParent, base, nil
}

// ensureParents 自动补齐缺失的父目录（模拟 tar 解包时的隐式 mkdir），
// 已存在但非目录的父节点按覆盖语义替换为目录。
func (fs *virtualFS) ensureParents(p string, layer int) {
	dir := path.Dir(p)
	if dir == "." || dir == "/" {
		return
	}
	parts := strings.Split(dir, "/")
	var cur string
	for _, part := range parts {
		if cur == "" {
			cur = part
		} else {
			cur = cur + "/" + part
		}
		node, ok := fs.nodes[cur]
		if !ok {
			fs.nodes[cur] = &vfsNode{kind: nodeDir, mode: 0o755, origin: layer}
		} else if node.kind != nodeDir {
			fs.nodes[cur] = &vfsNode{kind: nodeDir, mode: 0o755, origin: layer}
		}
	}
}

// upsert 写入或覆盖一个节点，父目录自动创建。
func (fs *virtualFS) upsert(p string, node *vfsNode) {
	fs.ensureParents(p, node.origin)
	fs.nodes[p] = node
}

// removeSubtree 删除节点及其全部子节点（whiteout 语义）。
func (fs *virtualFS) removeSubtree(p string) {
	if _, ok := fs.nodes[p]; !ok {
		return
	}
	prefix := p + "/"
	for key := range fs.nodes {
		if key == p || strings.HasPrefix(key, prefix) {
			delete(fs.nodes, key)
		}
	}
}

// applyOpaqueWhiteout 处理目录不透明标记：遮蔽该目录下来自更早层的
// 全部条目，当前层已写入的条目保留。
func (fs *virtualFS) applyOpaqueWhiteout(dirPath string, layer int) {
	prefix := dirPath + "/"
	for key, node := range fs.nodes {
		if strings.HasPrefix(key, prefix) && node.origin < layer {
			delete(fs.nodes, key)
		}
	}
}

// regularFiles 返回最终合并视图中的普通文件路径（含硬链接条目），按字典序。
func (fs *virtualFS) regularFiles() []string {
	var out []string
	for key, node := range fs.nodes {
		if node.kind == nodeRegular {
			out = append(out, key)
		}
	}
	sort.Strings(out)
	return out
}

// hasPath 报告最终视图中是否存在给定路径（任意节点类型）。
func (fs *virtualFS) hasPath(p string) bool {
	_, ok := fs.nodes[p]
	return ok
}

// nodeAt 返回指定路径节点，供测试与审计使用。
func (fs *virtualFS) nodeAt(p string) (*vfsNode, bool) {
	node, ok := fs.nodes[p]
	return node, ok
}

// isWhiteoutName 判断 tar 条目基础名是否为 OCI whiteout 标记。
func isWhiteoutName(base string) bool {
	return base == whiteoutOpaque || strings.HasPrefix(base, whiteoutPrefix)
}

// containsWhiteoutComponent 报告路径的任意组件（含最终组件）是否为
// whiteout 标记，用于拦截嵌套在路径中间的畸形标记。
func containsWhiteoutComponent(p string) bool {
	for _, part := range strings.Split(p, "/") {
		if isWhiteoutName(part) {
			return true
		}
	}
	return false
}

const (
	whiteoutPrefix = ".wh."
	whiteoutOpaque = ".wh..wh..opq"
)
