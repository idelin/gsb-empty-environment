package raidz_test

import (
	"bytes"
	"errors"
	"fmt"
	"math/bits"
	"testing"

	raidz "prescreen.local/ps-675f0b3e62"
)

func patternData(lengthSectors, sectorSize int) []byte {
	data := make([]byte, lengthSectors*sectorSize)
	for sector := 0; sector < lengthSectors; sector++ {
		for offset := 0; offset < sectorSize; offset++ {
			data[sector*sectorSize+offset] = byte((sector*131 + offset*17 + sectorSize*5) & 0xff)
		}
	}
	return data
}

func failureSubsets(diskCount, maxFailures int) [][]int {
	var subsets [][]int
	for mask := 0; mask < 1<<diskCount; mask++ {
		if bits.OnesCount(uint(mask)) > maxFailures {
			continue
		}
		subset := make([]int, 0, bits.OnesCount(uint(mask)))
		for disk := 0; disk < diskCount; disk++ {
			if mask&(1<<disk) != 0 {
				subset = append(subset, disk)
			}
		}
		subsets = append(subsets, subset)
	}
	return subsets
}

func exactFailureSubsets(diskCount, failureCount int) [][]int {
	var subsets [][]int
	for _, subset := range failureSubsets(diskCount, failureCount) {
		if len(subset) == failureCount {
			subsets = append(subsets, subset)
		}
	}
	return subsets
}

func uniquePositiveInts(values ...int) []int {
	seen := make(map[int]bool)
	var result []int
	for _, value := range values {
		if value <= 0 || seen[value] {
			continue
		}
		seen[value] = true
		result = append(result, value)
	}
	return result
}

type acceptanceCase struct {
	name   string
	config raidz.Config
	start  int
	length int
}

func buildAcceptanceCases() []acceptanceCase {
	var cases []acceptanceCase
	add := func(parity, diskCount, sectorSize, start, length int) {
		cases = append(cases, acceptanceCase{
			name: fmt.Sprintf("P%d_W%d_S%d_off%d_L%d", parity, diskCount, sectorSize, start, length),
			config: raidz.Config{
				DiskCount:  diskCount,
				Parity:     parity,
				SectorSize: sectorSize,
			},
			start:  start,
			length: length,
		})
	}

	for parity := 1; parity <= 3; parity++ {
		for _, diskCount := range []int{parity + 1, parity + 2, 6, 8, 10} {
			if diskCount <= parity {
				continue
			}
			dataWidth := diskCount - parity
			lengths := uniquePositiveInts(
				1,
				dataWidth-1,
				dataWidth,
				dataWidth+1,
				2*dataWidth,
				2*dataWidth+1,
				3*dataWidth+2,
			)
			for _, length := range lengths {
				for _, start := range []int{0, 17} {
					add(parity, diskCount, 512, start, length)
				}
			}
		}

		for _, length := range uniquePositiveInts(1, 5, 6, 11, 17) {
			add(parity, 8, 4096, 0, length)
		}
	}
	return cases
}

func checkLayoutInvariants(t *testing.T, config raidz.Config, start, length int, layout *raidz.Layout) {
	t.Helper()
	dataWidth := config.DiskCount - config.Parity
	wantRows := (length + dataWidth - 1) / dataWidth
	wantParity := wantRows * config.Parity
	wantSkip := raidz.SkipPadding(length+wantParity, config.Parity)

	if layout.RowCount != wantRows || len(layout.Rows) != wantRows {
		t.Fatalf("row count = %d/%d, want %d", layout.RowCount, len(layout.Rows), wantRows)
	}
	if layout.DataSectorCount != length || len(layout.DataColumns()) != length {
		t.Fatalf("data count = %d/%d, want %d", layout.DataSectorCount, len(layout.DataColumns()), length)
	}
	if layout.ParitySectorCount != wantParity || len(layout.ParityColumns()) != wantParity {
		t.Fatalf("parity count = %d/%d, want %d", layout.ParitySectorCount, len(layout.ParityColumns()), wantParity)
	}
	if layout.SkipSectorCount != wantSkip || len(layout.SkipColumns()) != wantSkip {
		t.Fatalf("skip count = %d/%d, want %d", layout.SkipSectorCount, len(layout.SkipColumns()), wantSkip)
	}
	if len(layout.Columns) != length+wantParity+wantSkip {
		t.Fatalf("column list length = %d, want %d", len(layout.Columns), length+wantParity+wantSkip)
	}

	locations := make(map[[2]int]bool)
	dataIndices := make(map[int]bool)
	for _, column := range layout.Columns {
		if column.DiskIdx < 0 || column.DiskIdx >= config.DiskCount {
			t.Fatalf("column has invalid disk index %d", column.DiskIdx)
		}
		if column.DiskSector < 0 {
			t.Fatalf("column has negative disk sector %d", column.DiskSector)
		}
		location := [2]int{column.DiskIdx, column.DiskSector}
		if locations[location] {
			t.Fatalf("duplicate physical column location %v", location)
		}
		locations[location] = true

		switch column.Kind {
		case raidz.ColumnData:
			if column.DataIndex < 0 || column.DataIndex >= length || dataIndices[column.DataIndex] {
				t.Fatalf("invalid or duplicate data index %d", column.DataIndex)
			}
			dataIndices[column.DataIndex] = true
		case raidz.ColumnParity:
			if column.ParityIndex < 0 || column.ParityIndex >= config.Parity {
				t.Fatalf("invalid parity index %d", column.ParityIndex)
			}
		case raidz.ColumnSkip:
			if column.SkipIndex < 0 || column.SkipIndex >= wantSkip {
				t.Fatalf("invalid skip index %d", column.SkipIndex)
			}
		default:
			t.Fatalf("unknown column kind %d", column.Kind)
		}
	}
	for dataIndex := 0; dataIndex < length; dataIndex++ {
		if !dataIndices[dataIndex] {
			t.Fatalf("missing logical data sector %d", dataIndex)
		}
	}

	for rowIndex, row := range layout.Rows {
		if row.Index != rowIndex || row.LogicalStart != rowIndex*dataWidth {
			t.Fatalf("row %d has unexpected identity", rowIndex)
		}
		wantData := dataWidth
		if remaining := length - rowIndex*dataWidth; remaining < wantData {
			wantData = remaining
		}
		if row.DataCount != wantData || len(row.DataColumns) != wantData {
			t.Fatalf("row %d data count = %d/%d, want %d", rowIndex, row.DataCount, len(row.DataColumns), wantData)
		}
		if row.ParityCount != config.Parity || len(row.ParityColumns) != config.Parity {
			t.Fatalf("row %d parity count is wrong", rowIndex)
		}
		wantRotation := (start + rowIndex) % config.DiskCount
		if row.Rotation != wantRotation || row.FirstParityDisk != wantRotation {
			t.Fatalf("row %d rotation = %d/%d, want %d", rowIndex, row.Rotation, row.FirstParityDisk, wantRotation)
		}
		for parityIndex, column := range row.ParityColumns {
			wantDisk := (wantRotation + parityIndex) % config.DiskCount
			if column.DiskIdx != wantDisk || column.DiskSector != start+rowIndex {
				t.Fatalf("row %d parity %d location = (%d,%d), want (%d,%d)",
					rowIndex, parityIndex, column.DiskIdx, column.DiskSector, wantDisk, start+rowIndex)
			}
		}

		regularDisks := make(map[int]bool)
		for _, column := range row.ParityColumns {
			if regularDisks[column.DiskIdx] {
				t.Fatalf("row %d duplicate regular parity disk %d", rowIndex, column.DiskIdx)
			}
			regularDisks[column.DiskIdx] = true
		}
		for dataIndex, column := range row.DataColumns {
			if regularDisks[column.DiskIdx] {
				t.Fatalf("row %d data and parity share disk %d", rowIndex, column.DiskIdx)
			}
			regularDisks[column.DiskIdx] = true
			wantDisk := (wantRotation + config.Parity + dataIndex) % config.DiskCount
			if column.DiskIdx != wantDisk || column.DiskSector != start+rowIndex {
				t.Fatalf("row %d data %d location = (%d,%d), want (%d,%d)",
					rowIndex, dataIndex, column.DiskIdx, column.DiskSector, wantDisk, start+rowIndex)
			}
		}
	}
}

func TestSkipPaddingFormula(t *testing.T) {
	for parity := 1; parity <= 3; parity++ {
		for length := 1; length <= 64; length++ {
			remainder := (length + parity) % (parity + 1)
			wantSkip := 0
			if remainder != 0 {
				wantSkip = parity + 1 - remainder
			}
			if got := raidz.ModuloPaddingRemainder(length, parity); got != remainder {
				t.Fatalf("P=%d L=%d remainder = %d, want %d", parity, length, got, remainder)
			}
			if got := raidz.SpecSkipPadding(length, parity); got != wantSkip {
				t.Fatalf("P=%d L=%d skip = %d, want %d", parity, length, got, wantSkip)
			}
			if got := raidz.SkipPadding(length+parity, parity); got != wantSkip {
				t.Fatalf("P=%d L=%d direct skip = %d, want %d", parity, length, got, wantSkip)
			}
		}
	}

	explicit := map[int]map[int]int{
		1: {1: 0, 2: 1, 3: 0, 4: 1},
		2: {1: 0, 2: 2, 3: 1, 4: 0, 5: 2},
		3: {1: 0, 2: 3, 3: 2, 4: 1, 5: 0},
	}
	for parity, values := range explicit {
		for length, want := range values {
			if got := raidz.SpecSkipPadding(length, parity); got != want {
				t.Fatalf("explicit P=%d L=%d skip = %d, want %d", parity, length, got, want)
			}
		}
	}
}

func TestKnownLayoutCoordinatesAndRotation(t *testing.T) {
	config := raidz.Config{DiskCount: 8, Parity: 2, SectorSize: 512}
	layout, err := config.Plan(0, 2)
	if err != nil {
		t.Fatal(err)
	}
	checkLayoutInvariants(t, config, 0, 2, layout)

	type location struct {
		disk   int
		sector int
		kind   raidz.ColumnKind
	}
	want := []location{
		{0, 0, raidz.ColumnParity},
		{1, 0, raidz.ColumnParity},
		{2, 0, raidz.ColumnData},
		{3, 0, raidz.ColumnData},
		{4, 0, raidz.ColumnSkip},
		{5, 0, raidz.ColumnSkip},
	}
	if len(layout.Columns) != len(want) {
		t.Fatalf("columns = %d, want %d", len(layout.Columns), len(want))
	}
	for i, wanted := range want {
		got := layout.Columns[i]
		if got.DiskIdx != wanted.disk || got.DiskSector != wanted.sector || got.Kind != wanted.kind {
			t.Fatalf("column %d = (%d,%d,%s), want (%d,%d,%s)",
				i, got.DiskIdx, got.DiskSector, got.Kind, wanted.disk, wanted.sector, wanted.kind)
		}
	}

	rotatingConfig := raidz.Config{DiskCount: 5, Parity: 2, SectorSize: 512}
	rotatingLayout, err := rotatingConfig.Plan(0, 4)
	if err != nil {
		t.Fatal(err)
	}
	checkLayoutInvariants(t, rotatingConfig, 0, 4, rotatingLayout)
	if rotatingLayout.RowCount != 2 || rotatingLayout.SkipSectorCount != 1 {
		t.Fatalf("rotating layout rows=%d skip=%d", rotatingLayout.RowCount, rotatingLayout.SkipSectorCount)
	}
	if rotatingLayout.Rows[0].FirstParityDisk != 0 || rotatingLayout.Rows[1].FirstParityDisk != 1 {
		t.Fatalf("parity rotation did not advance independently: %d, %d",
			rotatingLayout.Rows[0].FirstParityDisk, rotatingLayout.Rows[1].FirstParityDisk)
	}
	lastSkip := rotatingLayout.SkipColumns()[0]
	if lastSkip.DiskIdx != 4 || lastSkip.DiskSector != 1 {
		t.Fatalf("final skip location = (%d,%d), want (4,1)", lastSkip.DiskIdx, lastSkip.DiskSector)
	}
}

func TestAcceptanceMatrix(t *testing.T) {
	for _, tc := range buildAcceptanceCases() {
		t.Run(tc.name, func(t *testing.T) {
			data := patternData(tc.length, tc.config.SectorSize)
			distribution, err := raidz.EncodeBlock(tc.config, tc.start, tc.length, data)
			if err != nil {
				t.Fatalf("EncodeBlock: %v", err)
			}
			checkLayoutInvariants(t, tc.config, tc.start, tc.length, distribution.Layout)

			for _, column := range distribution.Layout.DataColumns() {
				got := distribution.Disks[column.DiskIdx].Sectors[column.DiskSector]
				offset := column.DataIndex * tc.config.SectorSize
				want := data[offset : offset+tc.config.SectorSize]
				if !bytes.Equal(got, want) {
					t.Fatalf("data sector mismatch at disk=%d sector=%d logical=%d",
						column.DiskIdx, column.DiskSector, column.DataIndex)
				}
			}

			for _, missing := range failureSubsets(tc.config.DiskCount, tc.config.Parity) {
				recovered, err := distribution.Rebuild(missing...)
				if err != nil {
					t.Fatalf("rebuild with disks %v offline: %v", missing, err)
				}
				if !bytes.Equal(recovered, data) {
					t.Fatalf("byte-for-byte mismatch with disks %v offline", missing)
				}
			}
		})
	}
}

func TestSkipBytesAreIgnoredDuringRebuild(t *testing.T) {
	for parity := 1; parity <= 3; parity++ {
		t.Run(fmt.Sprintf("P%d", parity), func(t *testing.T) {
			config := raidz.Config{DiskCount: 10, Parity: parity, SectorSize: 512}
			length := 2
			data := patternData(length, config.SectorSize)
			distribution, err := raidz.EncodeBlock(config, 0, length, data)
			if err != nil {
				t.Fatal(err)
			}
			skipColumns := distribution.Layout.SkipColumns()
			if len(skipColumns) != parity {
				t.Fatalf("skip columns = %d, want %d", len(skipColumns), parity)
			}
			for _, column := range skipColumns {
				sector := distribution.Disks[column.DiskIdx].Sectors[column.DiskSector]
				for i := range sector {
					sector[i] = byte(0xA5 ^ i)
				}
			}
			for _, missing := range exactFailureSubsets(config.DiskCount, parity) {
				recovered, err := distribution.Rebuild(missing...)
				if err != nil {
					t.Fatalf("rebuild with corrupted skip and failures %v: %v", missing, err)
				}
				if !bytes.Equal(recovered, data) {
					t.Fatalf("data changed after corrupting skip sectors with failures %v", missing)
				}
			}
		})
	}
}

func TestMoreThanParityFailuresIsUnrecoverable(t *testing.T) {
	for parity := 1; parity <= 3; parity++ {
		config := raidz.Config{DiskCount: 8, Parity: parity, SectorSize: 512}
		length := config.DiskCount - parity + 1
		data := patternData(length, config.SectorSize)
		distribution, err := raidz.EncodeBlock(config, 0, length, data)
		if err != nil {
			t.Fatal(err)
		}
		for _, missing := range exactFailureSubsets(config.DiskCount, parity+1) {
			_, err := distribution.Rebuild(missing...)
			if !errors.Is(err, raidz.ErrTooManyFailures) {
				t.Fatalf("missing=%v error = %v, want %v", missing, err, raidz.ErrTooManyFailures)
			}
		}
	}
}

func TestConfigValidationAndDeviceAPI(t *testing.T) {
	if _, err := raidz.NewConfig(2, 2, 512); !errors.Is(err, raidz.ErrInvalidConfig) {
		t.Fatalf("W=P error = %v", err)
	}
	if _, err := raidz.NewConfig(4, 4, 512); !errors.Is(err, raidz.ErrInvalidConfig) {
		t.Fatalf("P=W error = %v", err)
	}
	if _, err := raidz.NewConfig(4, 4, 512); errors.Is(err, raidz.ErrTooManyFailures) {
		t.Fatal("unexpected failure error for invalid config")
	}
	if _, err := raidz.NewConfig(4, 9, 512); !errors.Is(err, raidz.ErrInvalidConfig) {
		t.Fatalf("bad P error = %v", err)
	}
	if _, err := raidz.NewConfig(4, 2, 0); !errors.Is(err, raidz.ErrInvalidConfig) {
		t.Fatalf("bad sector size error = %v", err)
	}
	if _, err := raidz.Map(4, 2, 512, -1, 1); !errors.Is(err, raidz.ErrInvalidBlock) {
		t.Fatalf("negative start error = %v", err)
	}

	config := raidz.Config{DiskCount: 4, Parity: 2, SectorSize: 512}
	device, err := raidz.NewDevice(config)
	if err != nil {
		t.Fatal(err)
	}
	data := patternData(3, config.SectorSize)
	layout, err := device.WriteBlock(10, 3, data)
	if err != nil {
		t.Fatal(err)
	}
	recovered, err := device.RebuildBlock(layout, 0, 3)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(recovered, data) {
		t.Fatal("device rebuild returned different bytes")
	}
}
