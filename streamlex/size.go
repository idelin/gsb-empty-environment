package streamlex

import "unsafe"

func unsafeSizeof(v Lexer) uintptr {
	return unsafe.Sizeof(v)
}
