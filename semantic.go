package toml

import (
	"fmt"
	"strings"
)

type nodeKind uint8

const (
	nodeTable nodeKind = iota + 1
	nodeValue
	nodeArrayTable
)

type node struct {
	kind     nodeKind
	children keyMap
	elems    []*node

	header   bool
	implicit bool
	dotted   bool
	inline   bool
	pos      Position
}

var (
	scalarValueMarker = &node{kind: nodeValue}
	inlineValueMarker = &node{kind: nodeValue, inline: true}
)

func newTableNode(dotted bool) *node {
	return &node{
		kind:   nodeTable,
		dotted: dotted,
	}
}

func (p *Parser) defineHeader(path []string, array bool, pos Position) (*node, []int, error) {
	if len(path) == 0 {
		return nil, nil, &ParseError{Position: pos, Message: "empty table header"}
	}
	var indexes []int
	markArray := func(i int) {
		if indexes == nil {
			indexes = make([]int, len(path))
			for j := range indexes {
				indexes[j] = -1
			}
		}
	}
	n := p.root
	for i, key := range path {
		last := i == len(path)-1
		if last {
			child, exists := n.children.get(key)
			if array {
				if !exists {
					child = &node{
						kind:  nodeArrayTable,
						pos:   pos,
						elems: []*node{newTableNode(false)},
					}
					n.children.set(key, child)
					markArray(i)
					indexes[i] = 0
					return child.elems[0], indexes, nil
				}
				if child == nil || child.kind != nodeArrayTable {
					return nil, nil, &ParseError{
						Position: pos,
						Message:  fmt.Sprintf("table %q conflicts with an existing non-array-table value", pathString(path[:i+1])),
					}
				}
				child.elems = append(child.elems, newTableNode(false))
				markArray(i)
				indexes[i] = len(child.elems) - 1
				return child.elems[len(child.elems)-1], indexes, nil
			}
			if !exists {
				child = newTableNode(false)
				child.header = true
				child.pos = pos
				n.children.set(key, child)
				return child, indexes, nil
			}
			if child == nil || child.kind == nodeArrayTable {
				return nil, nil, &ParseError{
					Position: pos,
					Message:  fmt.Sprintf("table %q conflicts with an existing array of tables", pathString(path[:i+1])),
				}
			}
			if child.kind != nodeTable {
				return nil, nil, &ParseError{
					Position: pos,
					Message:  fmt.Sprintf("table %q conflicts with an existing value", pathString(path[:i+1])),
				}
			}
			if child.header {
				return nil, nil, &ParseError{
					Position: pos,
					Message:  fmt.Sprintf("table %q is already explicitly defined", pathString(path[:i+1])),
				}
			}
			if child.dotted {
				return nil, nil, &ParseError{
					Position: pos,
					Message:  fmt.Sprintf("table %q was already defined by a dotted key", pathString(path[:i+1])),
				}
			}
			child.header = true
			child.implicit = false
			child.pos = pos
			return child, indexes, nil
		}

		child, exists := n.children.get(key)
		if !exists {
			child = newTableNode(false)
			child.implicit = true
			n.children.set(key, child)
			n = child
			continue
		}
		if child == nil {
			return nil, nil, &ParseError{
				Position: pos,
				Message:  fmt.Sprintf("key %q is not a table", pathString(path[:i+1])),
			}
		}
		switch child.kind {
		case nodeTable:
			n = child
		case nodeArrayTable:
			if len(child.elems) == 0 {
				return nil, nil, &ParseError{Position: pos, Message: "empty array of tables"}
			}
			markArray(i)
			indexes[i] = len(child.elems) - 1
			n = child.elems[len(child.elems)-1]
		default:
			return nil, nil, &ParseError{
				Position: pos,
				Message:  fmt.Sprintf("key %q is not a table", pathString(path[:i+1])),
			}
		}
	}
	return nil, indexes, nil
}

func pathString(path []string) string {
	return strings.Join(path, ".")
}

func (p *Parser) checkKeyPath(path []string, pos Position) error {
	return checkTablePath(p.cur, path, pos)
}

func checkTablePath(start *node, path []string, pos Position) error {
	n := start
	for i, key := range path {
		child, exists := n.children.get(key)
		last := i == len(path)-1
		if last {
			if exists {
				return &ParseError{
					Position: pos,
					Message:  fmt.Sprintf("duplicate key %q", pathString(path)),
				}
			}
			return nil
		}
		if !exists {
			return nil
		}
		if child == nil || child.kind != nodeTable {
			if child.inline {
				return &ParseError{
					Position: pos,
					Message:  fmt.Sprintf("cannot extend sealed inline table %q", pathString(path[:i+1])),
				}
			}
			return &ParseError{
				Position: pos,
				Message:  fmt.Sprintf("key %q is not a table", pathString(path[:i+1])),
			}
		}
		if child.header {
			return &ParseError{
				Position: pos,
				Message:  fmt.Sprintf("dotted key cannot redefine explicit table %q", pathString(path[:i+1])),
			}
		}
		n = child
	}
	return nil
}

func (p *Parser) insertKeyValue(path []string, kind ValueKind, pos Position) {
	n := p.cur
	for i, key := range path {
		if i == len(path)-1 {
			if kind == ValueInlineTable {
				n.children.set(key, inlineValueMarker)
			} else {
				n.children.set(key, scalarValueMarker)
			}
			return
		}
		child, exists := n.children.get(key)
		if !exists || child == nil {
			child = newTableNode(true)
			n.children.set(key, child)
		}
		n = child
	}
}

type valueNode struct {
	kind     nodeKind
	children map[string]*valueNode
	order    []string
	value    Value
}

func newValueTable() *valueNode {
	return &valueNode{kind: nodeTable, children: make(map[string]*valueNode)}
}

func checkInlinePath(root *valueNode, path []string, pos Position) error {
	n := root
	for i, key := range path {
		child := n.children[key]
		last := i == len(path)-1
		if last {
			if child != nil {
				return &ParseError{
					Position: pos,
					Message:  fmt.Sprintf("duplicate key %q in inline table", pathString(path)),
				}
			}
			return nil
		}
		if child == nil {
			return nil
		}
		if child.kind != nodeTable {
			return &ParseError{
				Position: pos,
				Message:  fmt.Sprintf("cannot extend sealed inline table %q", pathString(path[:i+1])),
			}
		}
		n = child
	}
	return nil
}

func insertInlineValue(root *valueNode, path []string, value Value, pos Position) {
	n := root
	for i, key := range path {
		child := n.children[key]
		if child == nil {
			child = &valueNode{kind: nodeTable, children: make(map[string]*valueNode)}
			n.children[key] = child
			n.order = append(n.order, key)
		}
		if i == len(path)-1 {
			child.kind = nodeValue
			child.value = value
			return
		}
		n = child
	}
}

func valueTableFromNode(n *valueNode) Value {
	value := Value{Kind: ValueInlineTable}
	value.Table.Entries = make([]TableEntry, 0, len(n.order))
	for _, key := range n.order {
		child := n.children[key]
		if child.kind == nodeTable {
			value.Table.Entries = append(value.Table.Entries, TableEntry{Key: key, Value: valueTableFromNode(child)})
		} else {
			value.Table.Entries = append(value.Table.Entries, TableEntry{Key: key, Value: child.value})
		}
	}
	return value
}

func copyStrings(in []string) []string {
	if len(in) == 0 {
		return nil
	}
	out := make([]string, len(in))
	copy(out, in)
	return out
}

func copyInts(in []int) []int {
	if len(in) == 0 {
		return nil
	}
	out := make([]int, len(in))
	copy(out, in)
	return out
}
