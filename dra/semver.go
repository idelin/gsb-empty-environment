package dra

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// ErrInvalidSemver is returned when a string is not a valid semantic version.
var ErrInvalidSemver = errors.New("dra: invalid semantic version")

// Version is a parsed semantic version (https://semver.org).
//
// The implementation accepts the usual MAJOR.MINOR.PATCH form as well as the
// abbreviated MAJOR and MAJOR.MINOR forms (missing components are treated as
// zero). A leading "v" is also accepted for compatibility with driver version
// strings. Build metadata is retained in String but ignored by Compare.
type Version struct {
	Major      uint64
	Minor      uint64
	Patch      uint64
	Prerelease string
	Build      string
}

// ParseSemver parses a semantic version.
func ParseSemver(s string) (Version, error) {
	original := s
	s = strings.TrimSpace(s)
	if s == "" {
		return Version{}, fmt.Errorf("%w: empty string", ErrInvalidSemver)
	}
	if (s[0] == 'v' || s[0] == 'V') && len(s) > 1 && s[1] >= '0' && s[1] <= '9' {
		s = s[1:]
	}

	var build string
	if i := strings.IndexByte(s, '+'); i >= 0 {
		build = s[i+1:]
		s = s[:i]
		if err := validateIdentifiers(build, true); err != nil {
			return Version{}, fmt.Errorf("%w: %q: build metadata: %v", ErrInvalidSemver, original, err)
		}
	}

	var prerelease string
	if i := strings.IndexByte(s, '-'); i >= 0 {
		prerelease = s[i+1:]
		s = s[:i]
		if err := validateIdentifiers(prerelease, false); err != nil {
			return Version{}, fmt.Errorf("%w: %q: prerelease: %v", ErrInvalidSemver, original, err)
		}
	}

	parts := strings.Split(s, ".")
	if len(parts) == 0 || len(parts) > 3 {
		return Version{}, fmt.Errorf("%w: %q: expected one to three numeric components", ErrInvalidSemver, original)
	}
	nums := make([]uint64, 3)
	for i, p := range parts {
		if p == "" {
			return Version{}, fmt.Errorf("%w: %q: empty numeric component", ErrInvalidSemver, original)
		}
		if len(p) > 1 && p[0] == '0' {
			return Version{}, fmt.Errorf("%w: %q: numeric component %q has a leading zero", ErrInvalidSemver, original, p)
		}
		n, err := strconv.ParseUint(p, 10, 64)
		if err != nil {
			return Version{}, fmt.Errorf("%w: %q: numeric component %q: %v", ErrInvalidSemver, original, p, err)
		}
		nums[i] = n
	}

	return Version{
		Major:      nums[0],
		Minor:      nums[1],
		Patch:      nums[2],
		Prerelease: prerelease,
		Build:      build,
	}, nil
}

func validateIdentifiers(s string, build bool) error {
	if s == "" {
		return errors.New("empty")
	}
	for _, id := range strings.Split(s, ".") {
		if id == "" {
			return errors.New("empty identifier")
		}
		numeric := true
		for i := 0; i < len(id); i++ {
			c := id[i]
			switch {
			case c >= '0' && c <= '9':
			case c >= 'a' && c <= 'z', c >= 'A' && c <= 'Z', c == '-':
				numeric = false
			default:
				return fmt.Errorf("invalid character %q", c)
			}
		}
		if numeric && !build && len(id) > 1 && id[0] == '0' {
			return fmt.Errorf("numeric identifier %q has a leading zero", id)
		}
		if numeric {
			if _, err := strconv.ParseUint(id, 10, 64); err != nil {
				return fmt.Errorf("numeric identifier %q is too large", id)
			}
		}
	}
	return nil
}

// String returns the canonical textual representation of v, including build
// metadata when present.
func (v Version) String() string {
	s := fmt.Sprintf("%d.%d.%d", v.Major, v.Minor, v.Patch)
	if v.Prerelease != "" {
		s += "-" + v.Prerelease
	}
	if v.Build != "" {
		s += "+" + v.Build
	}
	return s
}

// Compare returns -1, 0, or 1 when v is less than, equal to, or greater than
// other. Build metadata does not participate in precedence.
func (v Version) Compare(other Version) int {
	if c := compareUint(v.Major, other.Major); c != 0 {
		return c
	}
	if c := compareUint(v.Minor, other.Minor); c != 0 {
		return c
	}
	if c := compareUint(v.Patch, other.Patch); c != 0 {
		return c
	}
	return comparePrerelease(v.Prerelease, other.Prerelease)
}

func compareUint(a, b uint64) int {
	switch {
	case a < b:
		return -1
	case a > b:
		return 1
	default:
		return 0
	}
}

func comparePrerelease(a, b string) int {
	if a == b {
		return 0
	}
	// A version without a prerelease has higher precedence.
	if a == "" {
		return 1
	}
	if b == "" {
		return -1
	}
	as := strings.Split(a, ".")
	bs := strings.Split(b, ".")
	for i := 0; i < len(as) && i < len(bs); i++ {
		ai, aNum := parseNumericIdentifier(as[i])
		bi, bNum := parseNumericIdentifier(bs[i])
		switch {
		case aNum && bNum:
			if c := compareUint(ai, bi); c != 0 {
				return c
			}
		case aNum:
			return -1
		case bNum:
			return 1
		default:
			if as[i] < bs[i] {
				return -1
			}
			if as[i] > bs[i] {
				return 1
			}
		}
	}
	return compareUint(uint64(len(as)), uint64(len(bs)))
}

func parseNumericIdentifier(s string) (uint64, bool) {
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return 0, false
		}
	}
	n, err := strconv.ParseUint(s, 10, 64)
	return n, err == nil
}

// CompareSemver parses and compares two semantic version strings.
func CompareSemver(a, b string) (int, error) {
	av, err := ParseSemver(a)
	if err != nil {
		return 0, err
	}
	bv, err := ParseSemver(b)
	if err != nil {
		return 0, err
	}
	return av.Compare(bv), nil
}
