package fkcascade

import (
	"fmt"
	"reflect"
	"strconv"
	"strings"
)

// RowID is the engine-local immutable identity of a stored row. Business keys
// are the table's primary-key columns and foreign-key columns.
type RowID int64

// Value is a cell value. A nil interface value represents SQL NULL. The
// engine accepts bool, string, []byte, all signed/unsigned integer kinds and
// float32/float64; any other type is encoded with its dynamic type name so
// that equality and map keys remain deterministic within a process.
type Value = any

// canonicalAtom returns a deterministic, self-delimiting string encoding of a
// single cell value. Numeric kinds are normalized so that int(1) and
// int64(1) compare equal, matching SQL value comparison for common cases.
func canonicalAtom(v any) string {
	if v == nil {
		return "N:"
	}
	switch x := v.(type) {
	case bool:
		if x {
			return "B:1:"
		}
		return "B:0:"
	case string:
		return "S:" + strconv.Itoa(len(x)) + ":" + x + "|"
	case []byte:
		return "Y:" + strconv.Itoa(len(x)) + ":" + string(x) + "|"
	case int:
		return "I:" + strconv.FormatInt(int64(x), 10) + "|"
	case int8:
		return "I:" + strconv.FormatInt(int64(x), 10) + "|"
	case int16:
		return "I:" + strconv.FormatInt(int64(x), 10) + "|"
	case int32:
		return "I:" + strconv.FormatInt(int64(x), 10) + "|"
	case int64:
		return "I:" + strconv.FormatInt(x, 10) + "|"
	case uint:
		return "U:" + strconv.FormatUint(uint64(x), 10) + "|"
	case uint8:
		return "U:" + strconv.FormatUint(uint64(x), 10) + "|"
	case uint16:
		return "U:" + strconv.FormatUint(uint64(x), 10) + "|"
	case uint32:
		return "U:" + strconv.FormatUint(uint64(x), 10) + "|"
	case uint64:
		return "U:" + strconv.FormatUint(x, 10) + "|"
	case float32:
		return "F:" + strconv.FormatFloat(float64(x), 'g', -1, 32) + "|"
	case float64:
		return "F:" + strconv.FormatFloat(x, 'g', -1, 64) + "|"
	}
	rv := reflect.ValueOf(v)
	switch rv.Kind() {
	case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64:
		return "I:" + strconv.FormatInt(rv.Int(), 10) + "|"
	case reflect.Uint, reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64, reflect.Uintptr:
		return "U:" + strconv.FormatUint(rv.Uint(), 10) + "|"
	case reflect.Float32, reflect.Float64:
		return "F:" + strconv.FormatFloat(rv.Float(), 'g', -1, 64) + "|"
	case reflect.String:
		s := rv.String()
		return "S:" + strconv.Itoa(len(s)) + ":" + s + "|"
	case reflect.Bool:
		if rv.Bool() {
			return "B:1:"
		}
		return "B:0:"
	}
	return "X:" + reflect.TypeOf(v).String() + "=" + fmt.Sprintf("%#v", v) + "|"
}

// canonicalKey encodes a composite key as a single comparable string. Each
// atom is self-delimiting (length-prefixed for strings/bytes), so encodings
// of different key lengths cannot collide.
func canonicalKey(vals []any) string {
	var b strings.Builder
	b.WriteString("K")
	b.WriteString(strconv.Itoa(len(vals)))
	b.WriteByte(':')
	for _, v := range vals {
		b.WriteString(canonicalAtom(v))
	}
	return b.String()
}

// valuesEqual reports whether two cell values are equal under SQL-ish
// equality (NULL is not equal to anything, including NULL).
func valuesEqual(a, b any) bool {
	if a == nil || b == nil {
		return false
	}
	return canonicalAtom(a) == canonicalAtom(b)
}

// keyMatch reports whether a foreign-key value tuple matches a referenced key
// tuple component by component using equality join semantics. NULL components
// never match.
func keyMatch(fkVals, refVals []any) bool {
	if len(fkVals) != len(refVals) {
		return false
	}
	for i := range fkVals {
		if !valuesEqual(fkVals[i], refVals[i]) {
			return false
		}
	}
	return true
}

// keyChanged reports whether any paired component differs under equality.
func keyChanged(oldVals, newVals []any) bool {
	if len(oldVals) != len(newVals) {
		return true
	}
	for i := range oldVals {
		if !valuesEqual(oldVals[i], newVals[i]) {
			return true
		}
	}
	return false
}

// pickColumns extracts the named columns from a row value map in the given
// order. Missing columns and explicit nil both yield nil.
func pickColumns(values map[string]any, cols []string) []any {
	out := make([]any, len(cols))
	for i, c := range cols {
		out[i] = values[c]
	}
	return out
}

func countNulls(vals []any) int {
	n := 0
	for _, v := range vals {
		if v == nil {
			n++
		}
	}
	return n
}

func cloneValues(in map[string]any) map[string]any {
	if in == nil {
		return map[string]any{}
	}
	out := make(map[string]any, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}

func formatKey(vals []any) string {
	parts := make([]string, len(vals))
	for i, v := range vals {
		if v == nil {
			parts[i] = "NULL"
			continue
		}
		parts[i] = fmt.Sprintf("%v", v)
	}
	return "(" + strings.Join(parts, ", ") + ")"
}
