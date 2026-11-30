package arrowipc

import (
	"fmt"
	"io"
)

// StreamWriter emits a schema followed by dictionary and record batch frames.
// NewStreamWriter writes the schema immediately. Close writes the EOS marker.
type StreamWriter struct {
	writer io.Writer
	schema Schema
	closed bool
}

// NewStreamWriter creates a writer and emits the initial schema message.
func NewStreamWriter(w io.Writer, schema Schema) (*StreamWriter, error) {
	if w == nil {
		return nil, fmt.Errorf("%w: nil writer", ErrInvalidData)
	}
	if err := validateSchema(schema); err != nil {
		return nil, err
	}
	writer := &StreamWriter{writer: w, schema: schema}
	frame, err := MarshalSchema(schema)
	if err != nil {
		return nil, err
	}
	if err := writeFull(w, frame); err != nil {
		return nil, err
	}
	return writer, nil
}

// WriteDictionary emits one dictionary batch.
func (w *StreamWriter) WriteDictionary(id int64, isDelta bool, values *Array) error {
	if w == nil || w.closed {
		return fmt.Errorf("%w: stream writer is closed", ErrInvalidData)
	}
	field, ok := dictionaryField(w.schema, id)
	if !ok {
		return fmt.Errorf("%w: dictionary id %d is not in the schema", ErrDictionary, id)
	}
	if !sameValueShape(fieldFromArray(values), field) {
		return fmt.Errorf("%w: dictionary id %d values do not match schema type", ErrDictionary, id)
	}
	frame, err := MarshalDictionaryBatch(id, isDelta, values)
	if err != nil {
		return err
	}
	return writeFull(w.writer, frame)
}

// WriteBatch emits one record batch.
func (w *StreamWriter) WriteBatch(batch RecordBatch) error {
	if w == nil || w.closed {
		return fmt.Errorf("%w: stream writer is closed", ErrInvalidData)
	}
	frame, err := MarshalRecordBatch(w.schema, batch)
	if err != nil {
		return err
	}
	return writeFull(w.writer, frame)
}

// Close writes the end-of-stream marker. It is idempotent.
func (w *StreamWriter) Close() error {
	if w == nil {
		return nil
	}
	if w.closed {
		return nil
	}
	w.closed = true
	return writeFull(w.writer, EOS())
}

func writeFull(w io.Writer, data []byte) error {
	for len(data) > 0 {
		n, err := w.Write(data)
		if err != nil {
			return err
		}
		if n <= 0 {
			return io.ErrShortWrite
		}
		data = data[n:]
	}
	return nil
}

// StreamReader consumes schema and dictionary frames and returns decoded,
// dictionary-indexed record batches. Dictionary messages are applied before
// each returned batch and every index is validated. Use Materialize on the
// dictionary store for value restoration.
type StreamReader struct {
	reader     io.Reader
	schema     *Schema
	dicts      *DictionaryStore
	reachedEOS bool
}

// NewStreamReader creates a streaming reader.
func NewStreamReader(r io.Reader) *StreamReader {
	return &StreamReader{reader: r, dicts: NewDictionaryStore()}
}

// Schema reports the schema after it has been read.
func (r *StreamReader) Schema() (Schema, bool) {
	if r == nil || r.schema == nil {
		return Schema{}, false
	}
	return *r.schema, true
}

// Dictionaries returns the live dictionary store owned by the reader.
func (r *StreamReader) Dictionaries() *DictionaryStore {
	if r == nil {
		return nil
	}
	return r.dicts
}

// Next returns the next record batch, applying intervening dictionary
// messages. End-of-stream is reported as io.EOF.
func (r *StreamReader) Next() (*RecordBatch, error) {
	if r == nil || r.reader == nil {
		return nil, fmt.Errorf("%w: nil stream reader", ErrInvalidData)
	}
	if r.reachedEOS {
		return nil, io.EOF
	}
	for {
		frame, err := ReadFrame(r.reader)
		if err != nil {
			if err == ErrEndOfStream || err == io.EOF {
				r.reachedEOS = true
				return nil, io.EOF
			}
			return nil, err
		}
		switch frame.Message.HeaderType {
		case MessageSchema:
			if r.schema != nil {
				return nil, fmt.Errorf("%w: duplicate schema message", ErrInvalidFrame)
			}
			r.schema = frame.Message.Schema
			if err := r.dicts.RegisterSchema(*r.schema); err != nil {
				return nil, err
			}
		case MessageDictionaryBatch:
			if r.schema == nil {
				return nil, fmt.Errorf("%w: dictionary before schema", ErrInvalidFrame)
			}
			if err := DecodeDictionaryBatch(*r.schema, *frame.Message.Dictionary, frame.Body, r.dicts); err != nil {
				return nil, err
			}
		case MessageRecordBatch:
			if r.schema == nil {
				return nil, fmt.Errorf("%w: record batch before schema", ErrInvalidFrame)
			}
			return DecodeRecordBatch(*r.schema, *frame.Message.RecordBatch, frame.Body, r.dicts)
		default:
			return nil, fmt.Errorf("%w: unsupported message type", ErrInvalidFrame)
		}
	}
}

// DecodeRecordBatch decodes a frame that must contain a RecordBatch message.
func (f *Frame) DecodeRecordBatch(schema Schema, dictionaries *DictionaryStore) (*RecordBatch, error) {
	if f == nil || f.Message == nil || f.Message.RecordBatch == nil {
		return nil, fmt.Errorf("%w: frame is not a record batch", ErrInvalidFrame)
	}
	return DecodeRecordBatch(schema, *f.Message.RecordBatch, f.Body, dictionaries)
}

// ApplyDictionary decodes and applies a frame that must contain a
// DictionaryBatch message.
func (f *Frame) ApplyDictionary(schema Schema, store *DictionaryStore) error {
	if f == nil || f.Message == nil || f.Message.Dictionary == nil {
		return fmt.Errorf("%w: frame is not a dictionary batch", ErrInvalidFrame)
	}
	return DecodeDictionaryBatch(schema, *f.Message.Dictionary, f.Body, store)
}
