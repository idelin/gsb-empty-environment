package exponentialhistogram

// bucketRing stores a dense, contiguous range of bucket counts in a circular
// buffer. Logical bucket indexes are absolute and can be negative. The ring
// grows in both directions and is only ever sized to the configured maximum
// span, so recording a value never requires an unbounded array.
type bucketRing struct {
	start  int
	length int
	head   int
	data   []uint64
}

func (r *bucketRing) empty() bool {
	return r.length == 0
}

func (r *bucketRing) end() int {
	return r.start + r.length - 1
}

func (r *bucketRing) mask() int {
	return len(r.data) - 1
}

func (r *bucketRing) physical(index int) int {
	return (r.head + index - r.start) & r.mask()
}

func (r *bucketRing) at(index int) uint64 {
	if r.empty() || index < r.start || index > r.end() {
		return 0
	}
	return r.data[r.physical(index)]
}

func (r *bucketRing) spanWith(index int) int {
	if r.empty() {
		return 1
	}
	start := r.start
	end := r.end()
	if index < start {
		start = index
	}
	if index > end {
		end = index
	}
	return end - start + 1
}

func (r *bucketRing) ensureCapacity(required int) {
	if required <= len(r.data) {
		return
	}
	capacity := len(r.data)
	if capacity == 0 {
		capacity = 4
	}
	for capacity < required {
		capacity <<= 1
	}

	data := make([]uint64, capacity)
	for i := 0; i < r.length; i++ {
		data[i] = r.data[(r.head+i)&r.mask()]
	}
	r.data = data
	r.head = 0
}

// add inserts or increments a bucket. It does not enforce the maximum span;
// callers use spanWith first and downsample before calling add.
func (r *bucketRing) add(index int, count uint64) {
	if count == 0 {
		return
	}
	if r.empty() {
		r.ensureCapacity(1)
		r.start = index
		r.length = 1
		r.head = 0
		r.data[0] = count
		return
	}

	switch {
	case index < r.start:
		delta := r.start - index
		required := r.length + delta
		r.ensureCapacity(required)
		r.head = (r.head - delta) & r.mask()
		r.start = index
		r.length = required
	case index > r.end():
		delta := index - r.end()
		required := r.length + delta
		r.ensureCapacity(required)
		r.length = required
	}
	r.data[r.physical(index)] += count
}

// downsample merges bucket 2k and 2k+1 into bucket k. This is exactly one
// scale reduction for an exponential histogram.
func (r *bucketRing) downsample() {
	if r.empty() {
		return
	}

	newStart := floorDivPow2(r.start, 1)
	newEnd := floorDivPow2(r.end(), 1)
	newLength := newEnd - newStart + 1
	capacity := 4
	for capacity < newLength {
		capacity <<= 1
	}
	data := make([]uint64, capacity)
	for index := r.start; index <= r.end(); index++ {
		count := r.at(index)
		if count == 0 {
			continue
		}
		data[floorDivPow2(index, 1)-newStart] += count
	}

	r.start = newStart
	r.length = newLength
	r.head = 0
	r.data = data
}

func (r *bucketRing) clone() bucketRing {
	if r.empty() {
		return bucketRing{}
	}
	data := make([]uint64, len(r.data))
	copy(data, r.data)
	return bucketRing{
		start:  r.start,
		length: r.length,
		head:   r.head,
		data:   data,
	}
}

func (r *bucketRing) total() uint64 {
	var total uint64
	for index := r.start; index <= r.end(); index++ {
		total += r.at(index)
	}
	return total
}

func (r *bucketRing) forEach(fn func(index int, count uint64)) {
	if r.empty() {
		return
	}
	for index := r.start; index <= r.end(); index++ {
		fn(index, r.at(index))
	}
}
