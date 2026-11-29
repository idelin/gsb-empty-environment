package morsel

// DefaultMorselSize is the default number of rows per morsel / DataChunk.
const DefaultMorselSize = 2048

// DataChunk is the unit of work flowing through a pipeline. Columns are
// plain int64 slices; N is the number of valid rows.
type DataChunk struct {
	Cols [][]int64
	N    int
}

// NewDataChunk allocates an empty chunk with the given column count and
// row capacity.
func NewDataChunk(cols, capacity int) *DataChunk {
	c := &DataChunk{Cols: make([][]int64, cols)}
	for i := range c.Cols {
		c.Cols[i] = make([]int64, 0, capacity)
	}
	return c
}

// AppendRow appends one row; len(vals) must equal the column count.
func (c *DataChunk) AppendRow(vals ...int64) {
	for i, v := range vals {
		c.Cols[i] = append(c.Cols[i], v)
	}
	c.N++
}

// Truncate returns a chunk limited to the first n rows, sharing the
// underlying column storage.
func (c *DataChunk) Truncate(n int) *DataChunk {
	if n >= c.N {
		return c
	}
	nc := &DataChunk{Cols: make([][]int64, len(c.Cols)), N: n}
	for i := range c.Cols {
		nc.Cols[i] = c.Cols[i][:n]
	}
	return nc
}

// Source produces the morsels of a pipeline. Implementations must be safe
// for concurrent calls with distinct indexes.
type Source interface {
	NumMorsels() int
	Morsel(idx int) (DataChunk, error)
}

// SliceSource serves morsels over in-memory column slices.
type SliceSource struct {
	cols   [][]int64
	n      int
	morsel int
}

// NewSliceSource builds a Source over cols (all columns must have equal
// length), emitting chunks of at most morsel rows.
func NewSliceSource(cols [][]int64, morsel int) *SliceSource {
	n := 0
	if len(cols) > 0 {
		n = len(cols[0])
	}
	if morsel <= 0 {
		morsel = DefaultMorselSize
	}
	return &SliceSource{cols: cols, n: n, morsel: morsel}
}

func (s *SliceSource) NumMorsels() int {
	if s.n == 0 {
		return 0
	}
	return (s.n + s.morsel - 1) / s.morsel
}

func (s *SliceSource) Morsel(idx int) (DataChunk, error) {
	start := idx * s.morsel
	end := start + s.morsel
	if end > s.n {
		end = s.n
	}
	cols := make([][]int64, len(s.cols))
	for i := range cols {
		cols[i] = s.cols[i][start:end]
	}
	return DataChunk{Cols: cols, N: end - start}, nil
}

// FuncSource builds morsels on demand; useful for synthetic data and for
// injecting failures.
type FuncSource struct {
	N int
	F func(idx int) (DataChunk, error)
}

func (s *FuncSource) NumMorsels() int { return s.N }

func (s *FuncSource) Morsel(idx int) (DataChunk, error) { return s.F(idx) }
