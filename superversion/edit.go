package superversion

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
)

var (
	// ErrCorruptManifest is returned when a manifest frame fails structural
	// validation (bad magic, length, checksum or payload encoding).
	ErrCorruptManifest = errors.New("superversion: corrupt manifest record")
	// ErrEditChain is returned when replayed edits do not form a strict
	// Sequence/PrevSequence chain.
	ErrEditChain = errors.New("superversion: version edit chain mismatch")
)

var editMagic = [4]byte{'V', 'E', 'D', 'I'}

const (
	editPayloadVersion byte = 1
	editHeaderLen           = 8 // magic(4) + payload length(4)
	editCRCLen              = 4
	maxEditPayload          = 256 << 20
)

var crcTable = crc32.MakeTable(crc32.Castagnoli)

// VersionEdit is an incremental, immutable description of the difference
// between two adjacent versions. Sequence and PrevSequence are assigned by
// the VersionSet when the edit is committed; callers only populate
// AddedFiles and DeletedFiles.
type VersionEdit struct {
	Sequence     int64
	PrevSequence int64
	AddedFiles   []FileMetadata
	DeletedFiles []uint64
}

// EncodeVersionEdit returns the self-checksumming on-wire frame of edit.
func EncodeVersionEdit(edit VersionEdit) []byte {
	return edit.encodedFrame()
}

// DecodeVersionEdit parses one frame produced by EncodeVersionEdit and
// verifies its magic, length and CRC32C checksum.
func DecodeVersionEdit(frame []byte) (VersionEdit, error) {
	return decodeVersionEditFrame(frame)
}

// encodedFrame serializes the edit as a self-checksumming frame:
//
//	"VEDI" | uint32 payload length | payload | uint32 CRC32C(payload)
func (e VersionEdit) encodedFrame() []byte {
	var varbuf [binary.MaxVarintLen64]byte
	payload := make([]byte, 0, 32+10*len(e.AddedFiles)+5*len(e.DeletedFiles))
	payload = append(payload, editPayloadVersion)

	putUvarint := func(v uint64) {
		payload = append(payload, varbuf[:binary.PutUvarint(varbuf[:], v)]...)
	}
	putVarint := func(v int64) {
		payload = append(payload, varbuf[:binary.PutVarint(varbuf[:], v)]...)
	}

	putVarint(e.Sequence)
	putVarint(e.PrevSequence)

	putUvarint(uint64(len(e.AddedFiles)))
	for _, f := range e.AddedFiles {
		putUvarint(f.FileNumber)
		putVarint(f.Size)
	}

	putUvarint(uint64(len(e.DeletedFiles)))
	for _, num := range e.DeletedFiles {
		putUvarint(num)
	}

	frame := make([]byte, 0, editHeaderLen+len(payload)+editCRCLen)
	frame = append(frame, editMagic[:]...)
	var lenbuf [4]byte
	binary.BigEndian.PutUint32(lenbuf[:], uint32(len(payload)))
	frame = append(frame, lenbuf[:]...)
	frame = append(frame, payload...)
	var crcbuf [4]byte
	binary.BigEndian.PutUint32(crcbuf[:], crc32.Checksum(payload, crcTable))
	frame = append(frame, crcbuf[:]...)
	return frame
}

// decodeVersionEditFrame decodes one complete frame and verifies its magic,
// length and checksum before touching the payload.
func decodeVersionEditFrame(frame []byte) (VersionEdit, error) {
	if len(frame) < editHeaderLen+editCRCLen {
		return VersionEdit{}, ErrCorruptManifest
	}
	if !bytes.Equal(frame[:4], editMagic[:]) {
		return VersionEdit{}, ErrCorruptManifest
	}
	payloadLen := binary.BigEndian.Uint32(frame[4:8])
	if int(payloadLen) > maxEditPayload ||
		len(frame) != editHeaderLen+int(payloadLen)+editCRCLen {
		return VersionEdit{}, ErrCorruptManifest
	}
	payload := frame[editHeaderLen : editHeaderLen+payloadLen]
	gotCRC := binary.BigEndian.Uint32(frame[editHeaderLen+payloadLen:])
	if gotCRC != crc32.Checksum(payload, crcTable) {
		return VersionEdit{}, ErrCorruptManifest
	}
	return decodeEditPayload(payload)
}

func decodeEditPayload(payload []byte) (VersionEdit, error) {
	if len(payload) == 0 || payload[0] != editPayloadVersion {
		return VersionEdit{}, ErrCorruptManifest
	}
	r := bytes.NewReader(payload[1:])

	readUvarint := func() (uint64, error) {
		v, err := binary.ReadUvarint(r)
		if err != nil {
			return 0, ErrCorruptManifest
		}
		return v, nil
	}
	readVarint := func() (int64, error) {
		v, err := binary.ReadVarint(r)
		if err != nil {
			return 0, ErrCorruptManifest
		}
		return v, nil
	}

	var edit VersionEdit
	var err error
	if edit.Sequence, err = readVarint(); err != nil {
		return VersionEdit{}, err
	}
	if edit.PrevSequence, err = readVarint(); err != nil {
		return VersionEdit{}, err
	}

	addedCount, err := readUvarint()
	if err != nil {
		return VersionEdit{}, err
	}
	if addedCount > maxEditPayload {
		return VersionEdit{}, ErrCorruptManifest
	}
	edit.AddedFiles = make([]FileMetadata, 0, addedCount)
	for i := uint64(0); i < addedCount; i++ {
		num, err := readUvarint()
		if err != nil {
			return VersionEdit{}, err
		}
		size, err := readVarint()
		if err != nil {
			return VersionEdit{}, err
		}
		edit.AddedFiles = append(edit.AddedFiles, FileMetadata{FileNumber: num, Size: size})
	}

	deletedCount, err := readUvarint()
	if err != nil {
		return VersionEdit{}, err
	}
	if deletedCount > maxEditPayload {
		return VersionEdit{}, ErrCorruptManifest
	}
	edit.DeletedFiles = make([]uint64, 0, deletedCount)
	for i := uint64(0); i < deletedCount; i++ {
		num, err := readUvarint()
		if err != nil {
			return VersionEdit{}, err
		}
		edit.DeletedFiles = append(edit.DeletedFiles, num)
	}

	if r.Len() != 0 {
		return VersionEdit{}, fmt.Errorf("%w: trailing payload bytes", ErrCorruptManifest)
	}
	return edit, nil
}

// ReadManifestEdits consumes all complete frames from r. A torn tail (partial
// frame, bad magic or checksum mismatch at the current boundary) terminates
// the scan cleanly and reports the byte offset of the last valid frame so
// the manifest can be truncated. Hard I/O errors are propagated.
func ReadManifestEdits(r io.Reader) (edits []VersionEdit, validLen int64, err error) {
	return readEditFrames(r)
}

// readEditFrames consumes all complete frames from r.
func readEditFrames(r io.Reader) (edits []VersionEdit, validLen int64, err error) {
	var header [editHeaderLen]byte
	var pos int64

	for {
		frameStart := pos
		n, readErr := io.ReadFull(r, header[:])
		pos += int64(n)
		if readErr == io.EOF {
			return edits, pos, nil
		}
		if readErr == io.ErrUnexpectedEOF {
			return edits, frameStart, nil
		}
		if readErr != nil {
			return edits, frameStart, readErr
		}
		if !bytes.Equal(header[:4], editMagic[:]) {
			return edits, frameStart, nil
		}
		payloadLen := binary.BigEndian.Uint32(header[4:])
		if payloadLen > maxEditPayload {
			return edits, frameStart, nil
		}

		body := make([]byte, int(payloadLen)+editCRCLen)
		m, readErr := io.ReadFull(r, body)
		pos += int64(m)
		if readErr == io.EOF || readErr == io.ErrUnexpectedEOF {
			return edits, frameStart, nil
		}
		if readErr != nil {
			return edits, frameStart, readErr
		}

		payload := body[:payloadLen]
		gotCRC := binary.BigEndian.Uint32(body[payloadLen:])
		if gotCRC != crc32.Checksum(payload, crcTable) {
			return edits, frameStart, nil
		}
		edit, decodeErr := decodeEditPayload(payload)
		if decodeErr != nil {
			return edits, frameStart, decodeErr
		}
		edits = append(edits, edit)
	}
}
