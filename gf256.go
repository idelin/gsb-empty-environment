package raidz

import "fmt"

const gfReductionByte byte = 0x1d

var gfMulTable [256][256]byte
var gfInverseTable [256]byte

func init() {
	for a := 0; a < 256; a++ {
		for b := 0; b < 256; b++ {
			gfMulTable[a][b] = gfMultiply(byte(a), byte(b))
		}
	}
	for a := 1; a < 256; a++ {
		gfInverseTable[a] = gfPower(byte(a), 254)
	}
}

func gfMultiply(a, b byte) byte {
	var product byte
	for b != 0 {
		if b&1 != 0 {
			product ^= a
		}
		highBit := a&0x80 != 0
		a <<= 1
		if highBit {
			a ^= gfReductionByte
		}
		b >>= 1
	}
	return product
}

func gfPower(base byte, exponent int) byte {
	result := byte(1)
	for exponent > 0 {
		if exponent&1 != 0 {
			result = gfMultiply(result, base)
		}
		base = gfMultiply(base, base)
		exponent >>= 1
	}
	return result
}

func gfMul(a, b byte) byte {
	return gfMulTable[a][b]
}

func gfInverse(a byte) byte {
	return gfInverseTable[a]
}

func gfXorMultiply(destination []byte, coefficient byte, source []byte) {
	if coefficient == 0 {
		return
	}
	if coefficient == 1 {
		for i := range destination {
			destination[i] ^= source[i]
		}
		return
	}
	for i := range destination {
		destination[i] ^= gfMul(coefficient, source[i])
	}
}

func gfInverseMatrix(matrix [][]byte) ([][]byte, error) {
	n := len(matrix)
	if n == 0 || len(matrix[0]) != n {
		return nil, fmt.Errorf("%w: invalid GF(256) matrix", ErrUnrecoverable)
	}

	augmented := make([][]byte, n)
	for i := 0; i < n; i++ {
		if len(matrix[i]) != n {
			return nil, fmt.Errorf("%w: invalid GF(256) matrix", ErrUnrecoverable)
		}
		augmented[i] = make([]byte, 2*n)
		copy(augmented[i], matrix[i])
		augmented[i][n+i] = 1
	}

	for column := 0; column < n; column++ {
		pivot := column
		for pivot < n && augmented[pivot][column] == 0 {
			pivot++
		}
		if pivot == n {
			return nil, fmt.Errorf("%w: GF(256) parity matrix is singular", ErrUnrecoverable)
		}
		augmented[column], augmented[pivot] = augmented[pivot], augmented[column]

		pivotInverse := gfInverse(augmented[column][column])
		for j := column; j < 2*n; j++ {
			augmented[column][j] = gfMul(augmented[column][j], pivotInverse)
		}

		for row := 0; row < n; row++ {
			if row == column {
				continue
			}
			factor := augmented[row][column]
			if factor == 0 {
				continue
			}
			for j := column; j < 2*n; j++ {
				augmented[row][j] ^= gfMul(factor, augmented[column][j])
			}
		}
	}

	inverse := make([][]byte, n)
	for i := 0; i < n; i++ {
		inverse[i] = append([]byte(nil), augmented[i][n:]...)
	}
	return inverse, nil
}

type gfCode struct {
	dataCount   int
	parityCount int
	coefficient [][]byte
}

func newGFCode(dataCount, parityCount int) (*gfCode, error) {
	if dataCount <= 0 {
		return nil, fmt.Errorf("%w: data count must be positive", ErrInvalidBlock)
	}
	if parityCount < 1 || parityCount > 3 {
		return nil, fmt.Errorf("%w: parity level must be 1, 2, or 3", ErrInvalidConfig)
	}
	if dataCount > 255 {
		return nil, fmt.Errorf("%w: GF(256) Vandermonde group supports at most 255 data sectors per row", ErrInvalidBlock)
	}

	code := &gfCode{
		dataCount:   dataCount,
		parityCount: parityCount,
		coefficient: make([][]byte, parityCount),
	}
	for parity := 0; parity < parityCount; parity++ {
		code.coefficient[parity] = make([]byte, dataCount)
		for data := 0; data < dataCount; data++ {
			point := byte(data + 1)
			code.coefficient[parity][data] = gfPower(point, parity)
		}
	}
	return code, nil
}

func (code *gfCode) encode(dataSectors [][]byte, sectorSize int) ([][]byte, error) {
	if len(dataSectors) != code.dataCount {
		return nil, fmt.Errorf("%w: expected %d data sectors, got %d", ErrInvalidBlock, code.dataCount, len(dataSectors))
	}
	paritySectors := make([][]byte, code.parityCount)
	for parity := 0; parity < code.parityCount; parity++ {
		paritySector := make([]byte, sectorSize)
		for data, sector := range dataSectors {
			if len(sector) != sectorSize {
				return nil, fmt.Errorf("%w: sector %d has length %d, want %d", ErrInvalidBlock, data, len(sector), sectorSize)
			}
			gfXorMultiply(paritySector, code.coefficient[parity][data], sector)
		}
		paritySectors[parity] = paritySector
	}
	return paritySectors, nil
}
