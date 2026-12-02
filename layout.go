package raidz

import (
	"errors"
	"fmt"
)

var (
	ErrInvalidConfig         = errors.New("raidz: invalid configuration")
	ErrInvalidBlock          = errors.New("raidz: invalid logical block")
	ErrTooManyFailures       = errors.New("raidz: more than P disks are offline")
	ErrUnrecoverable         = errors.New("raidz: RAID-Z block is unrecoverable")
	ErrMissingPhysicalSector = errors.New("raidz: required physical sector is unavailable")
)

type Level int

const (
	RAIDZ1 Level = 1
	RAIDZ2 Level = 2
	RAIDZ3 Level = 3
)

type Config struct {
	DiskCount  int `json:"diskCount"`
	Parity     int `json:"parity"`
	SectorSize int `json:"sectorSize"`
}

func NewConfig(diskCount, parity, sectorSize int) (Config, error) {
	config := Config{
		DiskCount:  diskCount,
		Parity:     parity,
		SectorSize: sectorSize,
	}
	return config, config.Validate()
}

func (c Config) Validate() error {
	if c.DiskCount <= 0 {
		return fmt.Errorf("%w: disk count W must be positive", ErrInvalidConfig)
	}
	if c.Parity < 1 || c.Parity > 3 {
		return fmt.Errorf("%w: P must be 1, 2, or 3, got %d", ErrInvalidConfig, c.Parity)
	}
	if c.DiskCount <= c.Parity {
		return fmt.Errorf("%w: W=%d must be greater than P=%d", ErrInvalidConfig, c.DiskCount, c.Parity)
	}
	if c.SectorSize <= 0 {
		return fmt.Errorf("%w: sector size must be positive", ErrInvalidConfig)
	}
	return nil
}

type ColumnKind int

const (
	ColumnData ColumnKind = iota + 1
	ColumnParity
	ColumnSkip
)

func (kind ColumnKind) String() string {
	switch kind {
	case ColumnData:
		return "data"
	case ColumnParity:
		return "parity"
	case ColumnSkip:
		return "skip"
	default:
		return "unknown"
	}
}

type PhysicalColumn struct {
	Row           int        `json:"row"`
	Slot          int        `json:"slot"`
	Kind          ColumnKind `json:"kind"`
	DiskIdx       int        `json:"diskIdx"`
	DiskSector    int        `json:"diskSector"`
	LogicalSector int        `json:"logicalSector,omitempty"`
	DataIndex     int        `json:"dataIndex,omitempty"`
	ParityIndex   int        `json:"parityIndex,omitempty"`
	SkipIndex     int        `json:"skipIndex,omitempty"`
	Rotation      int        `json:"rotation"`
}

type RowLayout struct {
	Index           int              `json:"index"`
	LogicalStart    int              `json:"logicalStart"`
	DataCount       int              `json:"dataCount"`
	ParityCount     int              `json:"parityCount"`
	SkipCount       int              `json:"skipCount"`
	Rotation        int              `json:"rotation"`
	FirstParityDisk int              `json:"firstParityDisk"`
	Columns         []PhysicalColumn `json:"columns"`
	DataColumns     []PhysicalColumn `json:"dataColumns"`
	ParityColumns   []PhysicalColumn `json:"parityColumns"`
	SkipColumns     []PhysicalColumn `json:"skipColumns"`
}

type Layout struct {
	Config
	StartSector        int              `json:"startSector"`
	LengthSectors      int              `json:"lengthSectors"`
	RowCount           int              `json:"rowCount"`
	RegularSectorCount int              `json:"regularSectorCount"`
	DataSectorCount    int              `json:"dataSectorCount"`
	ParitySectorCount  int              `json:"paritySectorCount"`
	SkipSectorCount    int              `json:"skipSectorCount"`
	Rows               []RowLayout      `json:"rows"`
	Columns            []PhysicalColumn `json:"columns"`
}

func ModuloPaddingRemainder(lengthSectors, parity int) int {
	return (lengthSectors + parity) % (parity + 1)
}

func SkipPadding(regularSectorCount, parity int) int {
	modulus := parity + 1
	remainder := regularSectorCount % modulus
	if remainder == 0 {
		return 0
	}
	return modulus - remainder
}

func SpecSkipPadding(lengthSectors, parity int) int {
	return SkipPadding(lengthSectors+parity, parity)
}

func (c Config) Plan(startSector, lengthSectors int) (*Layout, error) {
	if err := c.Validate(); err != nil {
		return nil, err
	}
	if startSector < 0 {
		return nil, fmt.Errorf("%w: start sector must be non-negative", ErrInvalidBlock)
	}
	if lengthSectors <= 0 {
		return nil, fmt.Errorf("%w: L must be positive", ErrInvalidBlock)
	}

	dataWidth := c.DiskCount - c.Parity
	rowCount := (lengthSectors + dataWidth - 1) / dataWidth
	paritySectorCount := rowCount * c.Parity
	regularSectorCount := lengthSectors + paritySectorCount
	skipSectorCount := SkipPadding(regularSectorCount, c.Parity)

	layout := &Layout{
		Config:             c,
		StartSector:        startSector,
		LengthSectors:      lengthSectors,
		RowCount:           rowCount,
		RegularSectorCount: regularSectorCount,
		DataSectorCount:    lengthSectors,
		ParitySectorCount:  paritySectorCount,
		SkipSectorCount:    skipSectorCount,
		Rows:               make([]RowLayout, 0, rowCount),
		Columns:            make([]PhysicalColumn, 0, lengthSectors+paritySectorCount+skipSectorCount),
	}

	for rowIndex := 0; rowIndex < rowCount; rowIndex++ {
		rowDataCount := dataWidth
		if remaining := lengthSectors - rowIndex*dataWidth; remaining < rowDataCount {
			rowDataCount = remaining
		}
		rotation := (startSector + rowIndex) % c.DiskCount
		diskOrder := make([]int, c.DiskCount)
		for offset := 0; offset < c.DiskCount; offset++ {
			diskOrder[offset] = (rotation + offset) % c.DiskCount
		}

		row := RowLayout{
			Index:           rowIndex,
			LogicalStart:    rowIndex * dataWidth,
			DataCount:       rowDataCount,
			ParityCount:     c.Parity,
			Rotation:        rotation,
			FirstParityDisk: diskOrder[0],
			Columns:         make([]PhysicalColumn, 0, c.Parity+rowDataCount+skipSectorCount),
			DataColumns:     make([]PhysicalColumn, 0, rowDataCount),
			ParityColumns:   make([]PhysicalColumn, 0, c.Parity),
			SkipColumns:     make([]PhysicalColumn, 0, 0),
		}

		for parityIndex := 0; parityIndex < c.Parity; parityIndex++ {
			column := PhysicalColumn{
				Row:         rowIndex,
				Slot:        parityIndex,
				Kind:        ColumnParity,
				DiskIdx:     diskOrder[parityIndex],
				DiskSector:  startSector + rowIndex,
				ParityIndex: parityIndex,
				Rotation:    rotation,
			}
			row.Columns = append(row.Columns, column)
			row.ParityColumns = append(row.ParityColumns, column)
		}

		for dataIndexInRow := 0; dataIndexInRow < rowDataCount; dataIndexInRow++ {
			globalDataIndex := row.LogicalStart + dataIndexInRow
			slot := c.Parity + dataIndexInRow
			column := PhysicalColumn{
				Row:           rowIndex,
				Slot:          slot,
				Kind:          ColumnData,
				DiskIdx:       diskOrder[slot],
				DiskSector:    startSector + rowIndex,
				LogicalSector: globalDataIndex,
				DataIndex:     globalDataIndex,
				Rotation:      rotation,
			}
			row.Columns = append(row.Columns, column)
			row.DataColumns = append(row.DataColumns, column)
		}

		if rowIndex == rowCount-1 {
			row.SkipCount = skipSectorCount
			freeSameRowDisks := c.DiskCount - c.Parity - rowDataCount
			for skipIndex := 0; skipIndex < skipSectorCount; skipIndex++ {
				var diskIdx int
				var diskSector int
				if skipIndex < freeSameRowDisks {
					slot := c.Parity + rowDataCount + skipIndex
					diskIdx = diskOrder[slot]
					diskSector = startSector + rowIndex
				} else {
					extraIndex := skipIndex - freeSameRowDisks
					diskIdx = diskOrder[skipIndex%c.DiskCount]
					diskSector = startSector + rowCount + extraIndex
				}
				column := PhysicalColumn{
					Row:        rowIndex,
					Slot:       c.Parity + rowDataCount + skipIndex,
					Kind:       ColumnSkip,
					DiskIdx:    diskIdx,
					DiskSector: diskSector,
					SkipIndex:  skipIndex,
					Rotation:   rotation,
				}
				row.Columns = append(row.Columns, column)
				row.SkipColumns = append(row.SkipColumns, column)
			}
		}

		layout.Rows = append(layout.Rows, row)
		layout.Columns = append(layout.Columns, row.Columns...)
	}

	return layout, nil
}

func Map(diskCount, parity, sectorSize, startSector, lengthSectors int) (*Layout, error) {
	config, err := NewConfig(diskCount, parity, sectorSize)
	if err != nil {
		return nil, err
	}
	return config.Plan(startSector, lengthSectors)
}

func (l *Layout) DataColumns() []PhysicalColumn {
	columns := make([]PhysicalColumn, 0, l.DataSectorCount)
	for _, row := range l.Rows {
		columns = append(columns, row.DataColumns...)
	}
	return columns
}

func (l *Layout) ParityColumns() []PhysicalColumn {
	columns := make([]PhysicalColumn, 0, l.ParitySectorCount)
	for _, row := range l.Rows {
		columns = append(columns, row.ParityColumns...)
	}
	return columns
}

func (l *Layout) SkipColumns() []PhysicalColumn {
	columns := make([]PhysicalColumn, 0, l.SkipSectorCount)
	for _, row := range l.Rows {
		columns = append(columns, row.SkipColumns...)
	}
	return columns
}
