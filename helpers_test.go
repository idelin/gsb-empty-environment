package rpki

import (
	"io/fs"
	"os"
	"path/filepath"
	"testing/fstest"
)

func writeTestFile(dir, name string, data []byte) error {
	return os.WriteFile(filepath.Join(dir, filepath.Base(name)), data, 0o644)
}

func osDirFS(dir string) fs.FS {
	return os.DirFS(dir)
}

func mapRepoFS(repo map[string][]byte) fstest.MapFS {
	out := fstest.MapFS{}
	for name, data := range repo {
		out[name] = &fstest.MapFile{Data: append([]byte(nil), data...)}
	}
	return out
}
