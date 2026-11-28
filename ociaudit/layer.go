package ociaudit

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/sha256"
	"encoding/hex"
	"io"
	"path"
	"strings"
)

// layerReport 记录单个层解包审计的结果。
type layerReport struct {
	Descriptor Descriptor
	DiffID     string
	Whiteouts  int
	OpaqueDirs []string
	EntryCount int
}

// extractLayer 对单个（可能 gzip 压缩的）tar 层做流式审计：
//   - 边读取边计算未压缩内容的 SHA-256（即 diff_id）；
//   - 在虚拟文件系统上按顺序模拟合并解包；
//   - 实时拦截路径穿越、设备节点、危险硬链接、符号链接置换与畸形 whiteout。
func extractLayer(fs *virtualFS, compressed []byte, desc Descriptor, layer int, subject string) (*layerReport, error) {
	stream, err := openLayerStream(compressed, desc, subject)
	if err != nil {
		return nil, err
	}

	digester := sha256.New()
	tr := tar.NewReader(io.TeeReader(stream, digester))
	report := &layerReport{Descriptor: desc}

	for {
		hdr, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, violationf(ViolationUnsafePath, subject, "tar stream is corrupted: %v", err)
		}
		report.EntryCount++
		if err := applyTarEntry(fs, tr, hdr, layer, subject, report); err != nil {
			return nil, err
		}
	}

	report.DiffID = sha256Prefix + hex.EncodeToString(digester.Sum(nil))
	return report, nil
}

// openLayerStream 根据 mediaType 与魔数选择解压方式。零外部依赖下仅支持
// 未压缩 tar 与 gzip；zstd 等压缩会被明确拒绝而非静默放行。
func openLayerStream(data []byte, desc Descriptor, subject string) (io.Reader, error) {
	media := desc.MediaType
	switch media {
	case MediaLayerTar:
		return bytes.NewReader(data), nil
	case MediaLayerTarGzip, "":
		// 缺失 mediaType 时回退到魔数嗅探，保证兼容性但不放松其他校验。
		if isGzipMagic(data) {
			zr, err := gzip.NewReader(bytes.NewReader(data))
			if err != nil {
				return nil, violationf(ViolationUnsafePath, subject, "invalid gzip layer: %v", err)
			}
			return zr, nil
		}
		if media == MediaLayerTarGzip {
			return nil, violation(ViolationUnsafePath, subject, "layer declares gzip but has no gzip magic bytes")
		}
		return bytes.NewReader(data), nil
	default:
		return nil, violationf(ViolationUnsupportedCompress, subject,
			"layer mediaType %q is not supported for offline unpacking", media)
	}
}

func isGzipMagic(data []byte) bool {
	return len(data) >= 2 && data[0] == 0x1f && data[1] == 0x8b
}

// applyTarEntry 在虚拟文件系统上应用单个 tar 条目。
func applyTarEntry(fs *virtualFS, tr *tar.Reader, hdr *tar.Header, layer int, subject string, report *layerReport) error {
	cleanName, err := cleanVirtualPath(hdr.Name, subject)
	if err != nil {
		return err
	}
	base := path.Base(cleanName)

	// whiteout 标记只允许作为目录条目下的最终文件名出现；任何中间路径
	// 组件含 ".wh." 前缀都是畸形投放（如 "a/.wh.dir/file"）。
	if containsWhiteoutComponent(cleanName) {
		if path.Dir(cleanName) != "." && !isWhiteoutName(base) {
			return violationf(ViolationMalformedWhiteout, subject,
				"whiteout marker %q must be the final path component", cleanName)
		}
		return applyWhiteout(fs, hdr, cleanName, layer, subject, report)
	}

	switch hdr.Typeflag {
	case tar.TypeBlock, tar.TypeChar:
		return violationf(ViolationDeviceNode, subject,
			"device node %q (typeflag %#x) is forbidden in image layers", cleanName, hdr.Typeflag)
	case tar.TypeSymlink:
		return applySymlink(fs, hdr, cleanName, layer, subject)
	case tar.TypeLink:
		return applyHardlink(fs, hdr, cleanName, layer, subject)
	case tar.TypeDir:
		safeName, err := safeWritePath(fs, cleanName, subject)
		if err != nil {
			return err
		}
		fs.upsert(safeName, &vfsNode{kind: nodeDir, mode: hdr.Mode, origin: layer})
	case tar.TypeReg, tar.TypeRegA:
		safeName, err := safeWritePath(fs, cleanName, subject)
		if err != nil {
			return err
		}
		if err := drainEntry(tr, subject); err != nil {
			return err
		}
		fs.upsert(safeName, &vfsNode{kind: nodeRegular, mode: hdr.Mode, origin: layer})
	case tar.TypeFifo:
		safeName, err := safeWritePath(fs, cleanName, subject)
		if err != nil {
			return err
		}
		if err := drainEntry(tr, subject); err != nil {
			return err
		}
		fs.upsert(safeName, &vfsNode{kind: nodeFifo, mode: hdr.Mode, origin: layer})
	default:
		// 未知 tar 类型不允许静默跳过，避免攻击载荷被审计盲区吞掉。
		return violationf(ViolationUnsafePath, subject,
			"tar entry %q has unsupported typeflag %#x", cleanName, hdr.Typeflag)
	}
	return nil
}

// safeWritePath 在任何写入/创建操作前解析父目录中的符号链接。
// 若父路径上存在指向绝对宿主机路径或逃出虚拟根的链接，直接阻断，
// 这是跨层 Symlink Swap 攻击的核心拦截点。
func safeWritePath(fs *virtualFS, cleanName, subject string) (string, error) {
	parent, base, err := fs.resolveWritePrefix(cleanName, subject)
	if err != nil {
		return "", err
	}
	if parent == "" {
		return base, nil
	}
	return parent + "/" + base, nil
}

// drainEntry 消费条目数据体。普通文件内容不落盘，但必须读完以保证
// diff_id 哈希覆盖完整未压缩字节流。
func drainEntry(tr *tar.Reader, subject string) error {
	if _, err := io.Copy(io.Discard, tr); err != nil {
		return violationf(ViolationUnsafePath, subject, "failed reading tar entry payload: %v", err)
	}
	return nil
}

// applySymlink 创建符号链接节点。符号链接本身可以存在（镜像常含合法
// 相对链接），逃逸在“经链接写入/解析”的时刻被拦截。
func applySymlink(fs *virtualFS, hdr *tar.Header, cleanName string, layer int, subject string) error {
	if hdr.Linkname == "" {
		return violationf(ViolationUnsafePath, subject, "symlink %q has an empty target", cleanName)
	}
	if strings.IndexByte(hdr.Linkname, 0) >= 0 {
		return violationf(ViolationUnsafePath, subject, "symlink %q target contains NUL byte", cleanName)
	}
	safeName, err := safeWritePath(fs, cleanName, subject)
	if err != nil {
		return err
	}
	fs.upsert(safeName, &vfsNode{
		kind:       nodeSymlink,
		mode:       hdr.Mode,
		linkTarget: hdr.Linkname,
		origin:     layer,
	})
	return nil
}

// applyHardlink 校验硬链接目标：目标必须在合并视图中真实存在、必须解析为
// 普通文件，且解析路径不得经过越界符号链接。
func applyHardlink(fs *virtualFS, hdr *tar.Header, cleanName string, layer int, subject string) error {
	if hdr.Linkname == "" {
		return violationf(ViolationHardlinkTarget, subject, "hardlink %q has an empty target", cleanName)
	}
	target, err := cleanVirtualPath(hdr.Linkname, subject)
	if err != nil {
		return violationf(ViolationHardlinkTarget, subject, "hardlink %q target is unsafe: %v", cleanName, err)
	}
	resolved, err := fs.resolve(target, subject)
	if err != nil {
		return violationf(ViolationHardlinkTarget, subject,
			"hardlink %q resolves to an out-of-root target: %v", cleanName, err)
	}
	targetNode, ok := fs.nodeAt(resolved)
	if !ok {
		return violationf(ViolationHardlinkTarget, subject,
			"hardlink %q points to missing target %q", cleanName, target)
	}
	if targetNode.kind != nodeRegular {
		return violationf(ViolationHardlinkTarget, subject,
			"hardlink %q target %q is not a regular file", cleanName, target)
	}
	// 硬链接创建本身也是一次写入，父路径上的符号链接置换必须拦截。
	safeName, err := safeWritePath(fs, cleanName, subject)
	if err != nil {
		return violationf(ViolationHardlinkTarget, subject,
			"hardlink %q creation crosses an unsafe symlink: %v", cleanName, err)
	}
	fs.upsert(safeName, &vfsNode{
		kind:       nodeRegular,
		mode:       hdr.Mode,
		origin:     layer,
		hardlinkOf: resolved,
	})
	return nil
}

// applyWhiteout 严格校验并应用 OCI whiteout 标记。
func applyWhiteout(fs *virtualFS, hdr *tar.Header, cleanName string, layer int, subject string, report *layerReport) error {
	dir, base := path.Split(cleanName)
	parent := strings.TrimSuffix(dir, "/")

	// 形态校验：whiteout 只能是零大小普通文件，符号链接/硬链接/设备等伪装一律拒绝。
	if hdr.Typeflag != tar.TypeReg && hdr.Typeflag != tar.TypeRegA {
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q must be a regular file, got typeflag %#x", cleanName, hdr.Typeflag)
	}
	if hdr.Size != 0 {
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q must have zero size, got %d bytes", cleanName, hdr.Size)
	}
	if hdr.Linkname != "" {
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q must not carry a link target", cleanName)
	}

	// whiteout 标记只能位于目录条目下，根目录白名单（".wh.foo" 位于根）允许，
	// 但父目录必须真实存在，防止向不存在/越界的父目录投放删除标记。
	if parent != "" {
		resolvedParent, err := fs.resolve(parent, subject)
		if err != nil {
			return violationf(ViolationMalformedWhiteout, subject,
				"whiteout %q parent is unsafe: %v", cleanName, err)
		}
		parentNode, ok := fs.nodeAt(resolvedParent)
		if !ok {
			return violationf(ViolationMalformedWhiteout, subject,
				"whiteout %q references missing parent directory %q", cleanName, parent)
		}
		if parentNode.kind != nodeDir {
			return violationf(ViolationMalformedWhiteout, subject,
				"whiteout %q parent %q is not a directory", cleanName, parent)
		}
	}

	if base == whiteoutOpaque {
		if parent == "" {
			return violation(ViolationMalformedWhiteout, subject,
				"opaque whiteout cannot be placed at the filesystem root")
		}
		resolvedParent, err := fs.resolve(parent, subject)
		if err != nil {
			return violationf(ViolationMalformedWhiteout, subject,
				"opaque whiteout %q parent is unsafe: %v", cleanName, err)
		}
		fs.applyOpaqueWhiteout(resolvedParent, layer)
		report.OpaqueDirs = append(report.OpaqueDirs, resolvedParent)
		report.Whiteouts++
		return nil
	}

	targetName := strings.TrimPrefix(base, whiteoutPrefix)
	if err := validateWhiteoutTarget(targetName, cleanName, subject); err != nil {
		return err
	}

	targetPath := targetName
	if parent != "" {
		resolvedParent, err := fs.resolve(parent, subject)
		if err != nil {
			return violationf(ViolationMalformedWhiteout, subject,
				"whiteout %q parent is unsafe: %v", cleanName, err)
		}
		targetPath = resolvedParent + "/" + targetName
	}
	// 对目标路径做一次符号链接解析，确保删除不会经越界链接作用到根外。
	if _, err := fs.resolve(targetPath, subject); err != nil {
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q target is unsafe: %v", cleanName, err)
	}
	fs.removeSubtree(targetPath)
	report.Whiteouts++
	return nil
}

// validateWhiteoutTarget 拒绝畸形的单文件 whiteout 目标名。
func validateWhiteoutTarget(target, fullName, subject string) error {
	switch target {
	case "", ".", "..":
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q has an invalid deletion target %q", fullName, target)
	}
	if strings.ContainsAny(target, `/\`) {
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q target %q must not contain path separators", fullName, target)
	}
	if target == "." || strings.HasPrefix(target, ".wh.") {
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q has a nested or recursive whiteout target %q", fullName, target)
	}
	cleaned := path.Clean(target)
	if cleaned != target || cleaned == "." || strings.HasPrefix(cleaned, "../") {
		return violationf(ViolationMalformedWhiteout, subject,
			"whiteout %q target %q is malformed", fullName, target)
	}
	return nil
}
