package zipstream_test

import (
	"testing"

	"formal.local/w11-3a34e05762/zipstream"
)

type zipstreamOption = zipstream.Option

func newParserWithCollector(c *zipstream.Collector, opts ...zipstream.Option) *zipstream.Parser {
	return zipstream.NewParser(c, opts...)
}

// parseBytes feeds data with the given plan and runs Finish.
func parseBytes(t *testing.T, data []byte, plan chunkPlan, opts ...zipstream.Option) (*zipstream.Collector, error) {
	t.Helper()
	c := zipstream.NewCollector()
	p := zipstream.NewParser(c, opts...)
	if err := feedChunks(p, data, plan); err != nil {
		return c, err
	}
	if err := p.Finish(); err != nil {
		return c, err
	}
	return c, nil
}
