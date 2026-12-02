package raidz

import (
	"fmt"
)

type DiskImage struct {
	Sectors map[int][]byte
}

func NewDiskImage() *DiskImage {
	return &DiskImage{Sectors: make(map[int][]byte)}
}

func (d *DiskImage) ReadSector(sector int) ([]byte, bool) {
	if d == nil || d.Sectors == nil {
		return nil, false
	}
	sectorBytes, ok := d.Sectors[sector]
	return sectorBytes, ok
}

type BlockDistribution struct {
	Layout *Layout
	Disks  []*DiskImage
}

func EncodeBlock(config Config, startSector, lengthSectors int, data []byte) (*BlockDistribution, error) {
	layout, err := config.Plan(startSector, lengthSectors)
	if err != nil {
		return nil, err
	}
	if expected := lengthSectors * config.SectorSize; len(data) != expected {
		return nil, fmt.Errorf("%w: data length %d does not match L=%d and sector size %d (want %d bytes)",
			ErrInvalidBlock, len(data), lengthSectors, config.SectorSize, expected)
	}

	disks := make([]*DiskImage, config.DiskCount)
	for i := range disks {
		disks[i] = NewDiskImage()
	}
	if err := writeLayoutSectors(disks, layout, data); err != nil {
		return nil, err
	}
	return &BlockDistribution{Layout: layout, Disks: disks}, nil
}

func (distribution *BlockDistribution) Rebuild(missingDisks ...int) ([]byte, error) {
	if distribution == nil || distribution.Layout == nil {
		return nil, fmt.Errorf("%w: empty block distribution", ErrInvalidBlock)
	}
	return RebuildBlock(distribution.Layout, distribution.Disks, missingDisks)
}

type Device struct {
	Config Config
	Disks  []*DiskImage
}

func NewDevice(config Config) (*Device, error) {
	if err := config.Validate(); err != nil {
		return nil, err
	}
	disks := make([]*DiskImage, config.DiskCount)
	for i := range disks {
		disks[i] = NewDiskImage()
	}
	return &Device{Config: config, Disks: disks}, nil
}

func (device *Device) WriteBlock(startSector, lengthSectors int, data []byte) (*Layout, error) {
	if device == nil {
		return nil, fmt.Errorf("%w: nil device", ErrInvalidConfig)
	}
	layout, err := device.Config.Plan(startSector, lengthSectors)
	if err != nil {
		return nil, err
	}
	if expected := lengthSectors * device.Config.SectorSize; len(data) != expected {
		return nil, fmt.Errorf("%w: data length %d does not match %d bytes", ErrInvalidBlock, len(data), expected)
	}
	if err := writeLayoutSectors(device.Disks, layout, data); err != nil {
		return nil, err
	}
	return layout, nil
}

func (device *Device) RebuildBlock(layout *Layout, missingDisks ...int) ([]byte, error) {
	if device == nil {
		return nil, fmt.Errorf("%w: nil device", ErrInvalidConfig)
	}
	return RebuildBlock(layout, device.Disks, missingDisks)
}

func writeLayoutSectors(disks []*DiskImage, layout *Layout, data []byte) error {
	sectorSize := layout.SectorSize
	for _, row := range layout.Rows {
		code, err := newGFCode(row.DataCount, layout.Parity)
		if err != nil {
			return err
		}

		dataSectors := make([][]byte, row.DataCount)
		for localIndex, column := range row.DataColumns {
			offset := column.DataIndex * sectorSize
			if offset < 0 || offset+sectorSize > len(data) {
				return fmt.Errorf("%w: data sector %d is outside input", ErrInvalidBlock, column.DataIndex)
			}
			sectorBytes := make([]byte, sectorSize)
			copy(sectorBytes, data[offset:offset+sectorSize])
			dataSectors[localIndex] = sectorBytes

			disk := disks[column.DiskIdx]
			if disk.Sectors == nil {
				disk.Sectors = make(map[int][]byte)
			}
			disk.Sectors[column.DiskSector] = sectorBytes
		}

		paritySectors, err := code.encode(dataSectors, sectorSize)
		if err != nil {
			return err
		}
		for parityIndex, column := range row.ParityColumns {
			disk := disks[column.DiskIdx]
			if disk.Sectors == nil {
				disk.Sectors = make(map[int][]byte)
			}
			disk.Sectors[column.DiskSector] = paritySectors[parityIndex]
		}

		for _, column := range row.SkipColumns {
			disk := disks[column.DiskIdx]
			if disk.Sectors == nil {
				disk.Sectors = make(map[int][]byte)
			}
			disk.Sectors[column.DiskSector] = make([]byte, sectorSize)
		}
	}
	return nil
}

func RebuildBlock(layout *Layout, disks []*DiskImage, missingDisks []int) ([]byte, error) {
	if layout == nil {
		return nil, fmt.Errorf("%w: nil layout", ErrInvalidBlock)
	}
	config := layout.Config
	if err := config.Validate(); err != nil {
		return nil, err
	}
	if len(disks) != config.DiskCount {
		return nil, fmt.Errorf("%w: expected %d disk images, got %d", ErrInvalidConfig, config.DiskCount, len(disks))
	}

	offline := make(map[int]struct{}, len(missingDisks))
	for _, diskIndex := range missingDisks {
		if diskIndex < 0 || diskIndex >= config.DiskCount {
			return nil, fmt.Errorf("%w: disk index %d outside [0,%d)", ErrInvalidBlock, diskIndex, config.DiskCount)
		}
		offline[diskIndex] = struct{}{}
	}
	if len(offline) > config.Parity {
		return nil, fmt.Errorf("%w: %d distinct offline disks exceed P=%d", ErrTooManyFailures, len(offline), config.Parity)
	}

	recovered := make([]byte, layout.LengthSectors*config.SectorSize)
	for _, row := range layout.Rows {
		if err := rebuildRow(row, config, disks, offline, recovered); err != nil {
			return nil, err
		}
	}
	return recovered, nil
}

func rebuildRow(row RowLayout, config Config, disks []*DiskImage, offline map[int]struct{}, recovered []byte) error {
	sectorSize := config.SectorSize
	code, err := newGFCode(row.DataCount, config.Parity)
	if err != nil {
		return err
	}

	knownData := make([][]byte, row.DataCount)
	missingLocal := make([]int, 0)
	for localIndex, column := range row.DataColumns {
		if _, isOffline := offline[column.DiskIdx]; isOffline {
			missingLocal = append(missingLocal, localIndex)
			continue
		}
		sectorBytes, ok := disks[column.DiskIdx].ReadSector(column.DiskSector)
		if !ok || len(sectorBytes) != sectorSize {
			return fmt.Errorf("%w: row %d data sector disk=%d sector=%d",
				ErrMissingPhysicalSector, row.Index, column.DiskIdx, column.DiskSector)
		}
		knownData[localIndex] = sectorBytes
		destination := recovered[(row.LogicalStart+localIndex)*sectorSize:]
		copy(destination, sectorBytes)
	}

	if len(missingLocal) == 0 {
		return nil
	}

	type paritySample struct {
		parityIndex int
		sector      []byte
		adjusted    []byte
	}
	availableParity := make([]paritySample, 0, row.ParityCount)
	for parityIndex, column := range row.ParityColumns {
		if _, isOffline := offline[column.DiskIdx]; isOffline {
			continue
		}
		sectorBytes, ok := disks[column.DiskIdx].ReadSector(column.DiskSector)
		if !ok || len(sectorBytes) != sectorSize {
			return fmt.Errorf("%w: row %d parity sector disk=%d sector=%d",
				ErrMissingPhysicalSector, row.Index, column.DiskIdx, column.DiskSector)
		}
		adjusted := append([]byte(nil), sectorBytes...)
		for dataIndex, dataSector := range knownData {
			if dataSector == nil {
				continue
			}
			gfXorMultiply(adjusted, code.coefficient[parityIndex][dataIndex], dataSector)
		}
		availableParity = append(availableParity, paritySample{
			parityIndex: parityIndex,
			sector:      sectorBytes,
			adjusted:    adjusted,
		})
	}

	missingCount := len(missingLocal)
	if len(availableParity) < missingCount {
		return fmt.Errorf("%w: row %d has %d missing data sectors but only %d readable parity sectors",
			ErrUnrecoverable, row.Index, missingCount, len(availableParity))
	}

	var solveError error
	found := false
	if err := enumerateCombinations(len(availableParity), missingCount, func(indices []int) bool {
		matrix := make([][]byte, missingCount)
		for equationRow, parityPosition := range indices {
			parityIndex := availableParity[parityPosition].parityIndex
			matrix[equationRow] = make([]byte, missingCount)
			for unknownColumn, localDataIndex := range missingLocal {
				matrix[equationRow][unknownColumn] = code.coefficient[parityIndex][localDataIndex]
			}
		}
		inverse, inverseErr := gfInverseMatrix(matrix)
		if inverseErr != nil {
			solveError = inverseErr
			return false
		}

		for unknownColumn, localDataIndex := range missingLocal {
			restored := make([]byte, sectorSize)
			for byteIndex := 0; byteIndex < sectorSize; byteIndex++ {
				var value byte
				for equationRow, parityPosition := range indices {
					value ^= gfMul(inverse[unknownColumn][equationRow], availableParity[parityPosition].adjusted[byteIndex])
				}
				restored[byteIndex] = value
			}
			destination := recovered[(row.LogicalStart+localDataIndex)*sectorSize:]
			copy(destination, restored)
		}
		found = true
		return true
	}); err != nil {
		return err
	}
	if !found {
		if solveError != nil {
			return solveError
		}
		return fmt.Errorf("%w: row %d could not select an invertible GF(256) parity subsystem", ErrUnrecoverable, row.Index)
	}
	return nil
}

func enumerateCombinations(n, k int, visit func([]int) bool) error {
	if k < 0 || k > n {
		return fmt.Errorf("%w: invalid combination %d choose %d", ErrInvalidBlock, n, k)
	}
	indices := make([]int, k)
	var generate func(start, depth int) bool
	generate = func(start, depth int) bool {
		if depth == k {
			return visit(append([]int(nil), indices...))
		}
		for i := start; i <= n-(k-depth); i++ {
			indices[depth] = i
			if generate(i+1, depth+1) {
				return true
			}
		}
		return false
	}
	if k == 0 {
		visit(nil)
		return nil
	}
	generate(0, 0)
	return nil
}
