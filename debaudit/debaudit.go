// Package debaudit performs strict security audits of untrusted Debian
// binary packages (.deb) directly from their raw byte stream.
//
// The package validates the ar archive structure and member uniqueness,
// audits the embedded control.tar metadata and maintainer scripts, and
// simulates extraction of data.tar to defeat path traversal, symlink
// replacement and checksum-tampering attacks. It uses only the Go standard
// library (archive/tar and compress/gzip).
package debaudit

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"regexp"
)

// Config controls the audit policy. The zero value is not valid; build one
// with DefaultConfig and override individual fields as needed.
type Config struct {
	// MaxMemberBytes caps the decompressed size of any single tar member
	// and of the control file. It mitigates decompression-bomb memory use.
	MaxMemberBytes int64

	// ForbiddenScriptPatterns are regular expressions that must not match
	// any maintainer script (preinst/postinst/prerm/postrm). A match fails
	// the audit. An empty slice installs the built-in default patterns.
	ForbiddenScriptPatterns []string

	// AllowSUIDPaths is the whitelist of data.tar virtual paths permitted
	// to carry setuid/setgid bits. By default no path is allowed.
	AllowSUIDPaths []string

	// AllowAbsoluteSymlinks permits symlinks whose target is absolute or
	// whose resolution escapes the package root. Such links are a classic
	// host-escape primitive, so they are rejected by default.
	AllowAbsoluteSymlinks bool
}

// ScriptInfo records an audited maintainer script from control.tar.
type ScriptInfo struct {
	// Name is the root-level script name, e.g. "postinst".
	Name string
	// Mode is the permission bits recorded in the tar header.
	Mode int64
	// Size is the script length in bytes.
	Size int64
}

// Report is the structured result of a successful audit.
type Report struct {
	Package      string
	Version      string
	Architecture string

	// ControlCompressed reports whether control.tar used gzip compression.
	ControlCompressed bool
	// DataCompressed reports whether data.tar used gzip compression.
	DataCompressed bool

	// Scripts lists every maintainer script found in control.tar.
	Scripts []ScriptInfo
	// DataFiles lists every regular file (including hard links) observed
	// during the virtual extraction of data.tar.
	DataFiles []string
	// Symlinks lists every in-root symlink observed in data.tar.
	Symlinks []string

	// HasMD5Sums reports whether control.tar carried an md5sums manifest.
	HasMD5Sums bool
	// MD5Verified is true only when every data.tar regular file matched
	// the md5sums manifest with no missing or extra entries.
	MD5Verified bool
}

// policy is the resolved runtime configuration.
type policy struct {
	cfg               Config
	forbiddenPatterns []*regexp.Regexp
	suidWhitelist     map[string]bool
}

// DefaultConfig returns a safe baseline configuration.
func DefaultConfig() Config {
	return Config{
		MaxMemberBytes: 256 << 20,
		ForbiddenScriptPatterns: []string{
			`(?m)(^|[/\s])curl\s`,
			`(?m)(^|[/\s])wget\s`,
			`(?m)(^|[/\s])nc\s+.*-e`,
			`(?m)(^|[/\s])ncat\s+.*-e`,
			`(?m)(^|[/\s])busybox\s+nc\b`,
			`(?m)\brm\s+-rf?\s+/(\s|$)`,
			`(?m)\bmkfifo\b`,
			`(?m)/dev/tcp/`,
			`(?m)\beval\s*\(`,
		},
	}
}

// Audit reads a .deb from r and applies every structural and content check.
// A non-nil error means the package must be rejected; otherwise the returned
// Report describes the accepted package.
func Audit(r io.Reader, cfg Config) (*Report, error) {
	pol, err := newPolicy(cfg)
	if err != nil {
		return nil, err
	}

	members, err := parseAR(r)
	if err != nil {
		return nil, err
	}
	if err := enforceDebLayout(members); err != nil {
		return nil, err
	}

	var binary, control, data arMember
	for _, member := range members {
		switch classifyARMember(member.Name) {
		case arDebianBinary:
			binary = member
		case arControlTar:
			control = member
		case arDataTar:
			data = member
		}
	}

	if string(binary.Data) != "2.0\n" {
		return nil, fmt.Errorf("debian-binary: illegal content %q, want \"2.0\\n\"", string(binary.Data))
	}

	controlCompressed := bytes.HasSuffix([]byte(control.Name), []byte(".gz"))
	controlStream, err := openTar(control.Data, controlCompressed)
	if err != nil {
		return nil, fmt.Errorf("control.tar: %w", err)
	}
	meta, err := auditControl(controlStream, pol)
	if err != nil {
		return nil, err
	}

	dataCompressed := bytes.HasSuffix([]byte(data.Name), []byte(".gz"))
	dataStream, err := openTar(data.Data, dataCompressed)
	if err != nil {
		return nil, fmt.Errorf("data.tar: %w", err)
	}
	files, symlinks, md5Verified, err := auditData(dataStream, meta.md5sums, pol)
	if err != nil {
		return nil, err
	}

	return &Report{
		Package:           meta.fields["Package"],
		Version:           meta.fields["Version"],
		Architecture:      meta.fields["Architecture"],
		ControlCompressed: controlCompressed,
		DataCompressed:    dataCompressed,
		Scripts:           meta.scripts,
		DataFiles:         files,
		Symlinks:          symlinks,
		HasMD5Sums:        meta.md5sums != nil,
		MD5Verified:       md5Verified,
	}, nil
}

// enforceDebLayout verifies the mandatory ordering, uniqueness and whitelist
// rules of a Debian binary package:
//
//  1. debian-binary
//  2. control.tar[.gz]
//  3. data.tar[.gz]
//
// No duplicates, no extra members, no trailing payload are possible because
// the ar parser consumes the whole stream and every member is classified here.
func enforceDebLayout(members []arMember) error {
	expected := []arMemberKind{arDebianBinary, arControlTar, arDataTar}
	seen := make(map[arMemberKind]string, len(expected))
	for index, member := range members {
		kind := classifyARMember(member.Name)
		if kind == arUnknown {
			return fmt.Errorf("ar: member %q is not on the Debian member whitelist", member.Name)
		}
		if prior, ok := seen[kind]; ok {
			return fmt.Errorf("ar: duplicate %s member: %q and %q", kindName(kind), prior, member.Name)
		}
		if index >= len(expected) || kind != expected[index] {
			return fmt.Errorf("ar: member %d %q violates required member ordering", index, member.Name)
		}
		seen[kind] = member.Name
	}
	if len(members) != len(expected) {
		return fmt.Errorf("ar: expected exactly %d members, got %d", len(expected), len(members))
	}
	return nil
}

func kindName(kind arMemberKind) string {
	switch kind {
	case arDebianBinary:
		return "debian-binary"
	case arControlTar:
		return "control.tar"
	case arDataTar:
		return "data.tar"
	default:
		return "unknown"
	}
}

// newPolicy validates the configuration and precompiles script patterns.
func newPolicy(cfg Config) (*policy, error) {
	if cfg.MaxMemberBytes <= 0 {
		return nil, errors.New("config: MaxMemberBytes must be positive")
	}
	patterns := cfg.ForbiddenScriptPatterns
	if patterns == nil {
		patterns = DefaultConfig().ForbiddenScriptPatterns
	}
	compiled := make([]*regexp.Regexp, 0, len(patterns))
	for _, pattern := range patterns {
		expression, err := regexp.Compile(pattern)
		if err != nil {
			return nil, fmt.Errorf("config: invalid script pattern %q: %w", pattern, err)
		}
		compiled = append(compiled, expression)
	}
	whitelist := make(map[string]bool, len(cfg.AllowSUIDPaths))
	for _, path := range cfg.AllowSUIDPaths {
		whitelist[path] = true
	}
	return &policy{
		cfg:               cfg,
		forbiddenPatterns: compiled,
		suidWhitelist:     whitelist,
	}, nil
}

// openTar returns a tar reader over raw bytes, transparently gunzipping when
// compressed is true.
func openTar(raw []byte, compressed bool) (*tarReader, error) {
	var reader io.Reader = bytes.NewReader(raw)
	if compressed {
		gzipReader, err := newGzipReader(reader)
		if err != nil {
			return nil, err
		}
		reader = gzipReader
	}
	return newTarReader(reader), nil
}
