package snapshotter

import (
	"fmt"
	"strings"
)

// Mounts returns the OverlayFS or bind mount parameters for a key or
// committed name. A single-layer read-only View is returned as a read-only
// bind mount of its base layer; multiple lower layers are combined with an
// OverlayFS lowerdir stack.
func (s *Snapshotter) Mounts(key string) ([]Mount, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return nil, fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}

	switch record.State {
	case Active:
		return s.activeMountLocked(record)
	case View:
		return s.viewMountLocked(record)
	case Committed:
		return s.committedMountLocked(record)
	default:
		return nil, fmt.Errorf("%w: unknown snapshot state %q", ErrInvalidState, record.State)
	}
}

func (s *Snapshotter) activeMountLocked(record *snapshotRecord) ([]Mount, error) {
	if record.parentID == "" {
		path := s.layerPath(record.ID)
		return []Mount{{
			Type:     MountTypeBind,
			Source:   path,
			ReadOnly: false,
			Options:  []string{"bind"},
		}}, nil
	}

	chain, err := s.parentChainLocked(record, false)
	if err != nil {
		return nil, err
	}
	lowerDirs := s.layerPaths(chain)
	upperDir := s.layerPath(record.ID)
	workDir := s.workPath(record.ID)
	return []Mount{{
		Type:      MountTypeOverlay,
		Source:    "overlay",
		LowerDirs: lowerDirs,
		UpperDir:  upperDir,
		WorkDir:   workDir,
		ReadOnly:  false,
		Options: []string{
			"lowerdir=" + strings.Join(lowerDirs, ":"),
			"upperdir=" + upperDir,
			"workdir=" + workDir,
		},
	}}, nil
}

func (s *Snapshotter) viewMountLocked(record *snapshotRecord) ([]Mount, error) {
	chain, err := s.parentChainLocked(record, false)
	if err != nil {
		return nil, err
	}

	if len(chain) == 0 {
		path := s.layerPath(record.ID)
		return []Mount{{
			Type:     MountTypeBind,
			Source:   path,
			ReadOnly: true,
			Options:  []string{"bind", "ro"},
		}}, nil
	}

	lowerDirs := s.layerPaths(chain)
	if len(lowerDirs) == 1 {
		// A read-only view over a single base layer needs no overlay
		// indirection. Bind the base layer directly.
		return []Mount{{
			Type:      MountTypeBind,
			Source:    lowerDirs[0],
			LowerDirs: lowerDirs,
			ReadOnly:  true,
			Options:   []string{"bind", "ro"},
		}}, nil
	}

	return []Mount{{
		Type:      MountTypeOverlay,
		Source:    "overlay",
		LowerDirs: lowerDirs,
		ReadOnly:  true,
		Options: []string{
			"lowerdir=" + strings.Join(lowerDirs, ":"),
			"ro",
		},
	}}, nil
}

func (s *Snapshotter) committedMountLocked(record *snapshotRecord) ([]Mount, error) {
	chain, err := s.parentChainLocked(record, true)
	if err != nil {
		return nil, err
	}
	lowerDirs := s.layerPaths(chain)
	if len(lowerDirs) == 1 {
		return []Mount{{
			Type:      MountTypeBind,
			Source:    lowerDirs[0],
			LowerDirs: lowerDirs,
			ReadOnly:  true,
			Options:   []string{"bind", "ro"},
		}}, nil
	}

	return []Mount{{
		Type:      MountTypeOverlay,
		Source:    "overlay",
		LowerDirs: lowerDirs,
		ReadOnly:  true,
		Options: []string{
			"lowerdir=" + strings.Join(lowerDirs, ":"),
			"ro",
		},
	}}, nil
}

func (s *Snapshotter) layerPaths(records []*snapshotRecord) []string {
	paths := make([]string, 0, len(records))
	for _, record := range records {
		paths = append(paths, s.layerPath(record.ID))
	}
	return paths
}
