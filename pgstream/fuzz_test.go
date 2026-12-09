package pgstream_test

import (
	"testing"

	"formal.local/w10b3-388952ed9e/pgstream"
)

func FuzzParserNoPanicAndValidOffset(f *testing.F) {
	f.Add([]byte{0, 0, 0, 8, 0x00, 0x03, 0x00, 0x00, 0})
	f.Add(messageFrame(pgstream.MsgQuery, cstring("SELECT 1")))
	f.Add(sampleServerRowStream())
	f.Add(sampleCopyFailStream())

	f.Fuzz(func(t *testing.T, data []byte) {
		directions := []pgstream.Direction{
			pgstream.DirectionAuto,
			pgstream.DirectionClient,
			pgstream.DirectionServer,
		}
		for _, direction := range directions {
			parser := pgstream.NewParser(nil, pgstream.WithDirection(direction))
			err := parser.Feed(data)
			if err == nil {
				err = parser.Finish()
			}
			if parseErr, ok := pgstream.AsParseError(err); ok {
				if parseErr.Offset < 0 || parseErr.Offset > int64(len(data)) {
					t.Fatalf("direction=%v offset=%d outside [0,%d]: %v",
						direction, parseErr.Offset, len(data), parseErr)
				}
			}
		}
	})
}
