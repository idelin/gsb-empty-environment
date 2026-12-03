package autoscaler

// Resources is an abstract, integral resource vector. The package never
// assumes a particular unit: callers may use whole CPU cores, milli-CPU,
// bytes of memory, or any consistent unit across nodes and pods. All
// dimensions are compared independently.
type Resources struct {
	CPU     int64
	Memory  int64
	GPU     int64
	Storage int64
}

// Add returns r + o dimension by dimension.
func (r Resources) Add(o Resources) Resources {
	return Resources{
		CPU:     r.CPU + o.CPU,
		Memory:  r.Memory + o.Memory,
		GPU:     r.GPU + o.GPU,
		Storage: r.Storage + o.Storage,
	}
}

// Sub returns r - o. Negative values are clamped to zero.
func (r Resources) Sub(o Resources) Resources {
	return Resources{
		CPU:     max64(0, r.CPU-o.CPU),
		Memory:  max64(0, r.Memory-o.Memory),
		GPU:     max64(0, r.GPU-o.GPU),
		Storage: max64(0, r.Storage-o.Storage),
	}
}

// Fits reports whether r can be satisfied by available.
func (r Resources) Fits(available Resources) bool {
	return r.CPU <= available.CPU &&
		r.Memory <= available.Memory &&
		r.GPU <= available.GPU &&
		r.Storage <= available.Storage
}

// IsZero reports whether every dimension is zero.
func (r Resources) IsZero() bool {
	return r.CPU == 0 && r.Memory == 0 && r.GPU == 0 && r.Storage == 0
}

// WasteRatio returns the fraction of capacity left unused. A dimension with
// zero capacity is ignored. The result is in [0, 1]. A fully empty set of
// capacity is defined to have zero waste.
func (r Resources) WasteRatio(used Resources) float64 {
	var unused, total int64
	for _, pair := range [][2]int64{
		{r.CPU, used.CPU},
		{r.Memory, used.Memory},
		{r.GPU, used.GPU},
		{r.Storage, used.Storage},
	} {
		capacity, usedValue := pair[0], pair[1]
		if capacity <= 0 {
			continue
		}
		if usedValue > capacity {
			usedValue = capacity
		}
		unused += capacity - usedValue
		total += capacity
	}
	if total == 0 {
		return 0
	}
	return float64(unused) / float64(total)
}

func max64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}

func ceilDiv(a, b int64) int64 {
	if b <= 0 {
		return 0
	}
	if a <= 0 {
		return 0
	}
	return (a + b - 1) / b
}
