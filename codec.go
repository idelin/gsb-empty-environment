package txengine

import (
	"encoding/binary"
	"errors"
)

// EncodeLock serializes a lock for CFLock.
func EncodeLock(lock Lock) []byte { return encodeJSON(lock) }

// DecodeLock parses a CFLock value.
func DecodeLock(value []byte) (Lock, error) {
	var lock Lock
	if len(value) == 0 {
		return lock, errors.New("txengine: empty lock value")
	}
	if err := decodeJSON(value, &lock); err != nil {
		return lock, err
	}
	return lock, nil
}

// EncodeWrite serializes a write record for CFWrite.
func EncodeWrite(record WriteRecord) []byte { return encodeJSON(record) }

// DecodeWrite parses a CFWrite value.
func DecodeWrite(value []byte) (WriteRecord, error) {
	var record WriteRecord
	if len(value) == 0 {
		return record, errors.New("txengine: empty write record")
	}
	if err := decodeJSON(value, &record); err != nil {
		return record, err
	}
	return record, nil
}

// DataKey returns the CFData key for (key, start_ts).
func DataKey(key string, startTS uint64) []byte { return versionedKey(key, startTS) }

// WriteKey returns the CFWrite key for (key, version).
func WriteKey(key string, version uint64) []byte { return versionedKey(key, version) }

// DecodeDataKey extracts the user key and start_ts from a CFData key.
func DecodeDataKey(encoded []byte) (string, uint64, error) { return decodeVersionedKey(encoded) }

// DecodeWriteKey extracts the user key and version from a CFWrite key.
func DecodeWriteKey(encoded []byte) (string, uint64, error) { return decodeVersionedKey(encoded) }

func versionedKey(key string, version uint64) []byte {
	out := make([]byte, 4+len(key)+8)
	binary.BigEndian.PutUint32(out[:4], uint32(len(key)))
	copy(out[4:4+len(key)], key)
	binary.BigEndian.PutUint64(out[4+len(key):], version)
	return out
}

func decodeVersionedKey(encoded []byte) (string, uint64, error) {
	if len(encoded) < 12 {
		return "", 0, errors.New("txengine: malformed versioned key")
	}
	n := int(binary.BigEndian.Uint32(encoded[:4]))
	if n < 0 || len(encoded) != 4+n+8 {
		return "", 0, errors.New("txengine: malformed versioned key")
	}
	return string(encoded[4 : 4+n]), binary.BigEndian.Uint64(encoded[4+n:]), nil
}

func versionRange(key string) (start, end []byte) {
	prefix := make([]byte, 4+len(key))
	binary.BigEndian.PutUint32(prefix[:4], uint32(len(key)))
	copy(prefix[4:], key)

	end = append([]byte(nil), prefix...)
	for i := len(end) - 1; i >= 0; i-- {
		if end[i] != 0xff {
			end[i]++
			end = end[:i+1]
			return prefix, end
		}
	}
	return prefix, nil
}
