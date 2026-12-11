package main

/*
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
typedef struct {
    uint64_t start;
    uint64_t end;
} GsbHit;
*/
import "C"

import (
	"regexp"
	"unsafe"
)

type hit struct {
	start int
	end   int
}

//export GsbRegexScan
func GsbRegexScan(
	patternPtr *C.char,
	patternLength C.size_t,
	dataPtr *C.uchar,
	dataLength C.size_t,
	outPtr **C.GsbHit,
	outCount *C.size_t,
) C.int {
	patternBytes := unsafe.Slice((*byte)(unsafe.Pointer(patternPtr)), int(patternLength))
	rx, err := regexp.Compile(string(patternBytes))
	if err != nil {
		return 1
	}
	data := unsafe.Slice((*byte)(unsafe.Pointer(dataPtr)), int(dataLength))

	var hits []hit
	position := 0
	for position <= len(data) {
		location := rx.FindIndex(data[position:])
		if location == nil {
			break
		}
		start := position + location[0]
		end := position + location[1]
		hits = append(hits, hit{start: start, end: end})
		if end == start {
			position = start + 1
		} else {
			position = end
		}
		if position > len(data) {
			break
		}
	}

	*outCount = 0
	*outPtr = nil
	if len(hits) == 0 {
		return 0
	}

	byteCount := C.size_t(len(hits)) * C.size_t(unsafe.Sizeof(C.GsbHit{}))
	allocation := C.malloc(byteCount)
	if allocation == nil {
		return 2
	}
	output := unsafe.Slice((*C.GsbHit)(allocation), len(hits))
	for index, item := range hits {
		output[index] = C.GsbHit{
			start: C.uint64_t(item.start),
			end:   C.uint64_t(item.end),
		}
	}
	*outPtr = (*C.GsbHit)(allocation)
	*outCount = C.size_t(len(hits))
	return 0
}

//export GsbFreeHits
func GsbFreeHits(ptr unsafe.Pointer) {
	C.free(ptr)
}

func main() {}
