package partition

import (
	"fmt"
	"sort"
	"sync"
)

// Segment is an append-only physical/logical segment. Its records have dense
// offsets beginning at BaseOffset.
type Segment struct {
	BaseOffset int64
	records    []Record
	size       int
}

// NextOffset returns the offset immediately after the segment's last record.
func (s *Segment) NextOffset() int64 {
	if len(s.records) == 0 {
		return s.BaseOffset
	}
	return s.records[len(s.records)-1].Offset + 1
}

// SegmentInfo is an immutable snapshot of segment metadata.
type SegmentInfo struct {
	BaseOffset int64
	NextOffset int64
	Records    int
	Bytes      int
}

// Log is a segmented, dense, append-only partition log. It is safe for
// concurrent use. Segments are logical in-memory segments; the same rotation
// and truncation rules used by a broker segment log are represented directly.
type Log struct {
	mu                sync.RWMutex
	maxSegmentRecords int
	maxSegmentBytes   int
	segments          []*Segment
	nextOffset        int64
}

// NewLog creates an empty segmented log.
func NewLog(cfg Config) *Log {
	cfg = cfg.normalized()
	return &Log{
		maxSegmentRecords: cfg.MaxSegmentRecords,
		maxSegmentBytes:   cfg.MaxSegmentBytes,
		segments:          []*Segment{{BaseOffset: 0}},
	}
}

// LEO returns the Log End Offset, the next offset that will be assigned.
func (l *Log) LEO() int64 {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return l.nextOffset
}

// Append assigns the next dense offset and stamps the supplied leader epoch.
func (l *Log) Append(epoch int32, record Record) (Record, error) {
	l.mu.Lock()
	defer l.mu.Unlock()

	record = record.clone()
	record.Epoch = epoch
	record.Offset = l.nextOffset
	if err := l.rotateIfNeededLocked(record); err != nil {
		return Record{}, err
	}

	segment := l.segments[len(l.segments)-1]
	segment.records = append(segment.records, record)
	segment.size += recordWireSize(record)
	l.nextOffset++
	return record.clone(), nil
}

// AppendRecord appends a replicated record while preserving its leader-assigned
// offset and epoch. It requires the record to continue the dense local log.
func (l *Log) AppendRecord(record Record) (Record, error) {
	l.mu.Lock()
	defer l.mu.Unlock()

	record = record.clone()
	if record.Offset != l.nextOffset {
		return Record{}, fmt.Errorf("%w: expected offset %d, got %d", ErrBadOffset, l.nextOffset, record.Offset)
	}
	if err := l.rotateIfNeededLocked(record); err != nil {
		return Record{}, err
	}

	segment := l.segments[len(l.segments)-1]
	segment.records = append(segment.records, record)
	segment.size += recordWireSize(record)
	l.nextOffset++
	return record.clone(), nil
}

func (l *Log) rotateIfNeededLocked(record Record) error {
	last := l.segments[len(l.segments)-1]
	if len(last.records) == 0 {
		return nil
	}

	rotateByCount := l.maxSegmentRecords > 0 && len(last.records) >= l.maxSegmentRecords
	rotateByBytes := l.maxSegmentBytes > 0 && last.size > 0 &&
		last.size+recordWireSize(record) > l.maxSegmentBytes
	if !rotateByCount && !rotateByBytes {
		return nil
	}

	l.segments = append(l.segments, &Segment{BaseOffset: l.nextOffset})
	return nil
}

// Read returns up to maxRecords records starting at offset. A negative
// maxRecords means no limit.
func (l *Log) Read(offset int64, maxRecords int) ([]Record, error) {
	l.mu.RLock()
	defer l.mu.RUnlock()

	if offset < 0 {
		return nil, fmt.Errorf("%w: negative offset %d", ErrBadOffset, offset)
	}
	if offset > l.nextOffset {
		return nil, fmt.Errorf("%w: offset %d is after LEO %d", ErrBadOffset, offset, l.nextOffset)
	}
	if maxRecords == 0 {
		return []Record{}, nil
	}

	segmentIndex := sort.Search(len(l.segments), func(i int) bool {
		return l.segments[i].BaseOffset > offset
	}) - 1
	if segmentIndex < 0 {
		segmentIndex = 0
	}
	segment := l.segments[segmentIndex]
	start := int(offset - segment.BaseOffset)
	if start < 0 || start > len(segment.records) {
		return nil, fmt.Errorf("%w: offset %d is not inside segment base %d", ErrBadOffset, offset, segment.BaseOffset)
	}

	out := make([]Record, 0)
	for index := segmentIndex; index < len(l.segments); index++ {
		current := l.segments[index]
		begin := 0
		if index == segmentIndex {
			begin = start
		}
		for i := begin; i < len(current.records); i++ {
			if maxRecords > 0 && len(out) >= maxRecords {
				return out, nil
			}
			out = append(out, current.records[i].clone())
		}
	}
	return out, nil
}

// All returns a clone of every record in offset order.
func (l *Log) All() []Record {
	records, _ := l.Read(0, -1)
	return records
}

// TruncateTo removes every record with offset >= offset. Offset may equal the
// current LEO, in which case the log is unchanged. It returns removed records.
func (l *Log) TruncateTo(offset int64) ([]Record, error) {
	l.mu.Lock()
	defer l.mu.Unlock()

	if offset < 0 {
		return nil, fmt.Errorf("%w: negative truncation offset %d", ErrBadOffset, offset)
	}
	if offset > l.nextOffset {
		return nil, fmt.Errorf("%w: truncation offset %d exceeds LEO %d", ErrBadOffset, offset, l.nextOffset)
	}

	removed := make([]Record, 0)
	for index, segment := range l.segments {
		if segment.BaseOffset >= offset {
			for _, later := range l.segments[index:] {
				for _, record := range later.records {
					removed = append(removed, record.clone())
				}
			}
			l.segments = l.segments[:index]
			break
		}

		if segment.NextOffset() > offset {
			cut := int(offset - segment.BaseOffset)
			if cut < 0 || cut > len(segment.records) {
				return nil, fmt.Errorf("%w: bad cut %d in segment base %d", ErrBadOffset, cut, segment.BaseOffset)
			}
			for _, record := range segment.records[cut:] {
				removed = append(removed, record.clone())
			}
			for _, later := range l.segments[index+1:] {
				for _, record := range later.records {
					removed = append(removed, record.clone())
				}
			}
			segment.records = append([]Record(nil), segment.records[:cut]...)
			segment.size = 0
			for _, record := range segment.records {
				segment.size += recordWireSize(record)
			}
			l.segments = l.segments[:index+1]
			break
		}
	}

	l.nextOffset = offset
	if len(l.segments) == 0 {
		l.segments = []*Segment{{BaseOffset: offset}}
	}
	return removed, nil
}

// Segments returns metadata for all segments in base-offset order.
func (l *Log) Segments() []SegmentInfo {
	l.mu.RLock()
	defer l.mu.RUnlock()

	out := make([]SegmentInfo, 0, len(l.segments))
	for _, segment := range l.segments {
		out = append(out, SegmentInfo{
			BaseOffset: segment.BaseOffset,
			NextOffset: segment.NextOffset(),
			Records:    len(segment.records),
			Bytes:      segment.size,
		})
	}
	return out
}

// SegmentCount returns the number of current segments.
func (l *Log) SegmentCount() int {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return len(l.segments)
}
