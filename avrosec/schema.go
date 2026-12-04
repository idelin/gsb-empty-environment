package avrosec

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"strings"
)

// NodeKind enumerates the Avro schema types understood by the static analyzer
// and the bounded boundary walker.
type NodeKind int

const (
	KindUnknown NodeKind = iota
	KindNull
	KindBoolean
	KindInt
	KindLong
	KindFloat
	KindDouble
	KindBytes
	KindString
	KindFixed
	KindEnum
	KindRecord
	KindArray
	KindMap
	KindUnion
	KindRef
)

// Field is one record field.
type Field struct {
	Name string
	Type *Node
}

// Node is a compiled Avro schema node. Named definitions (record/enum/fixed)
// carry their full Name; KindRef nodes point at the resolved Target.
type Node struct {
	Kind     NodeKind
	Name     string
	Size     int64
	Symbols  []string
	Fields   []Field
	Items    *Node
	Values   *Node
	Branches []*Node
	Target   *Node
	Path     string
}

var primitiveKinds = map[string]NodeKind{
	"null":    KindNull,
	"boolean": KindBoolean,
	"int":     KindInt,
	"long":    KindLong,
	"float":   KindFloat,
	"double":  KindDouble,
	"bytes":   KindBytes,
	"string":  KindString,
}

var primitiveNames = map[NodeKind]string{
	KindNull:    "null",
	KindBoolean: "boolean",
	KindInt:     "int",
	KindLong:    "long",
	KindFloat:   "float",
	KindDouble:  "double",
	KindBytes:   "bytes",
	KindString:  "string",
}

// AnalyzeSchema parses and statically checks an avro.schema JSON document.
// Structural problems are returned as Findings (never as panics); a JSON
// syntax failure is reported with CodeSchemaInvalidJSON.
func AnalyzeSchema(raw []byte, opts Options) (*SchemaInfo, []Finding) {
	opts = opts.normalize()
	info := &SchemaInfo{Raw: append([]byte(nil), raw...)}

	if depth := jsonNestingDepth(raw); depth > opts.MaxJSONNesting {
		f := newFinding(CodeSchemaJSONTooDeep, SeverityBlock,
			fmt.Sprintf("schema JSON nesting depth %d exceeds limit %d (stack-exhaustion guard)",
				depth, opts.MaxJSONNesting))
		f.Path = "$"
		return info, []Finding{f}
	}

	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.UseNumber()
	var rootAny any
	if err := decoder.Decode(&rootAny); err != nil {
		f := newFinding(CodeSchemaInvalidJSON, SeverityBlock, err.Error())
		f.Path = "$"
		return info, []Finding{f}
	}
	var trailing any
	if err := decoder.Decode(&trailing); err != nil {
		// io.EOF means clean end of document; anything else is trailing junk
		// or a second JSON value.
		if err != io.EOF {
			f := newFinding(CodeSchemaInvalidJSON, SeverityBlock,
				fmt.Sprintf("trailing data after schema JSON: %v", err))
			f.Path = "$"
			return info, []Finding{f}
		}
	}

	compiler := &schemaCompiler{
		opts:     opts,
		registry: map[string]*Node{},
		simple:   map[string]*Node{},
	}
	compiler.root = compiler.compile(rootAny, "", "$", 1)
	info.Root = compiler.root
	compiler.resolveRefs()

	info.MaxDepth = compiler.maxDepth
	info.NamedCount = len(compiler.namedOrder)

	compiler.checkUnionBranches()
	if !opts.AllowRecursiveSchema {
		info.Cycles = compiler.detectCycles()
		for _, cycle := range info.Cycles {
			f := newFinding(CodeSchemaCycle, SeverityBlock,
				"cyclic named schema reference detected: "+strings.Join(cycle, " -> ")+
					" (recursive schema can exhaust a naive decoder stack)")
			f.Path = "$.definitions"
			compiler.issues = append(compiler.issues, f)
		}
	}

	return info, compiler.issues
}

type schemaCompiler struct {
	opts        Options
	registry    map[string]*Node // full name -> named node
	simple      map[string]*Node // simple name -> named node
	root        *Node
	namedOrder  []*Node
	refs        []*Node
	issues      []Finding
	maxDepth    int
	depthWarned bool
}

func (c *schemaCompiler) issue(code Code, path, message string) {
	f := newFinding(code, SeverityBlock, message)
	f.Path = path
	c.issues = append(c.issues, f)
}

// jsonNestingDepth scans JSON bytes and returns the maximum brace/bracket
// nesting depth while ignoring braces inside string literals.
func jsonNestingDepth(raw []byte) int {
	depth, maxDepth := 0, 0
	inString := false
	for i := 0; i < len(raw); i++ {
		ch := raw[i]
		if inString {
			if ch == '\\' {
				i++ // skip escaped byte
				continue
			}
			if ch == '"' {
				inString = false
			}
			continue
		}
		switch ch {
		case '"':
			inString = true
		case '{', '[':
			depth++
			if depth > maxDepth {
				maxDepth = depth
			}
		case '}', ']':
			if depth > 0 {
				depth--
			}
		}
	}
	return maxDepth
}

func (c *schemaCompiler) compile(value any, namespace, path string, depth int) *Node {
	if depth > c.opts.MaxSchemaDepth && !c.depthWarned {
		c.depthWarned = true
		c.issue(CodeSchemaDepthExceeded, path,
			fmt.Sprintf("schema nesting depth %d exceeds limit %d (deep-recursion guard)",
				depth, c.opts.MaxSchemaDepth))
	}
	if depth > c.maxDepth {
		c.maxDepth = depth
	}

	switch typed := value.(type) {
	case string:
		return c.reference(typed, namespace, path)
	case []any:
		return c.compileUnion(typed, namespace, path, depth)
	case map[string]any:
		return c.compileObject(typed, namespace, path, depth)
	case nil:
		c.issue(CodeSchemaUnsupported, path, "schema node is null")
		return &Node{Kind: KindUnknown, Path: path}
	default:
		c.issue(CodeSchemaUnsupported, path,
			fmt.Sprintf("unsupported schema JSON value %T", value))
		return &Node{Kind: KindUnknown, Path: path}
	}
}

func (c *schemaCompiler) reference(name, namespace, path string) *Node {
	if kind, ok := primitiveKinds[name]; ok {
		return &Node{Kind: kind, Name: name, Path: path}
	}
	ref := &Node{Kind: KindRef, Name: name, Path: path}
	c.refs = append(c.refs, ref)
	return ref
}

// resolveRefs binds every KindRef to its named definition. Unresolved names
// are reported; the scanner will not walk such a schema.
func (c *schemaCompiler) resolveRefs() {
	for _, ref := range c.refs {
		target := c.lookup(ref.Name)
		if target == nil {
			c.issue(CodeSchemaUnsupported, ref.Path,
				fmt.Sprintf("unresolved named schema reference %q", ref.Name))
			continue
		}
		ref.Target = target
	}
}

func (c *schemaCompiler) lookup(name string) *Node {
	if target, ok := c.registry[name]; ok {
		return target
	}
	if !strings.Contains(name, ".") {
		if target, ok := c.simple[name]; ok {
			return target
		}
	}
	return nil
}

func (c *schemaCompiler) register(node *Node, fullName string) {
	if existing, ok := c.registry[fullName]; ok && existing != node {
		c.issue(CodeSchemaDuplicateName, node.Path,
			fmt.Sprintf("named schema %q is defined more than once", fullName))
	}
	c.registry[fullName] = node
	c.simple[node.Name] = node
	c.namedOrder = append(c.namedOrder, node)
}

func (c *schemaCompiler) compileUnion(branches []any, namespace, path string, depth int) *Node {
	union := &Node{Kind: KindUnion, Path: path}
	for i, branch := range branches {
		branchPath := fmt.Sprintf("%s[%d]", path, i)
		if _, isUnion := branch.([]any); isUnion {
			c.issue(CodeUnionNestedUnion, branchPath,
				"union branch is itself a union (Avro unions must not nest)")
		}
		union.Branches = append(union.Branches, c.compile(branch, namespace, branchPath, depth+1))
	}
	return union
}

func (c *schemaCompiler) compileObject(obj map[string]any, namespace, path string, depth int) *Node {
	typeName, _ := obj["type"].(string)
	if typeName == "" {
		c.issue(CodeSchemaUnsupported, path, "schema object missing string \"type\"")
		return &Node{Kind: KindUnknown, Path: path}
	}
	if kind, ok := primitiveKinds[typeName]; ok {
		return &Node{Kind: kind, Name: typeName, Path: path}
	}

	switch typeName {
	case "record":
		node := &Node{Kind: KindRecord, Path: path}
		fullName, objNS := c.namedFullName(obj, namespace, path, node)
		node.Name = fullName
		if fullName == "" {
			return node
		}
		c.register(node, fullName)
		childNS := objNS
		if childNS == "" {
			childNS = namespace
		}
		fieldsRaw, _ := obj["fields"].([]any)
		for i, fieldRaw := range fieldsRaw {
			fieldObj, ok := fieldRaw.(map[string]any)
			if !ok {
				c.issue(CodeSchemaUnsupported, fmt.Sprintf("%s.fields[%d]", path, i),
					"record field must be a JSON object")
				continue
			}
			fieldName, _ := fieldObj["name"].(string)
			if fieldName == "" {
				c.issue(CodeSchemaUnsupported, fmt.Sprintf("%s.fields[%d]", path, i),
					"record field missing \"name\"")
			}
			fieldPath := fmt.Sprintf("%s.fields[%d].type", path, i)
			fieldType := c.compile(fieldObj["type"], childNS, fieldPath, depth+1)
			node.Fields = append(node.Fields, Field{Name: fieldName, Type: fieldType})
		}
		return node

	case "enum":
		node := &Node{Kind: KindEnum, Path: path}
		fullName, _ := c.namedFullName(obj, namespace, path, node)
		node.Name = fullName
		if fullName == "" {
			return node
		}
		c.register(node, fullName)
		symbolsRaw, _ := obj["symbols"].([]any)
		seenSymbols := map[string]bool{}
		for i, sym := range symbolsRaw {
			name, ok := sym.(string)
			if !ok || name == "" {
				c.issue(CodeSchemaUnsupported, fmt.Sprintf("%s.symbols[%d]", path, i),
					"enum symbol must be a non-empty string")
				continue
			}
			if seenSymbols[name] {
				c.issue(CodeSchemaDuplicateName, fmt.Sprintf("%s.symbols[%d]", path, i),
					fmt.Sprintf("enum %q repeats symbol %q", fullName, name))
			}
			seenSymbols[name] = true
			node.Symbols = append(node.Symbols, name)
		}
		return node

	case "fixed":
		node := &Node{Kind: KindFixed, Path: path}
		fullName, _ := c.namedFullName(obj, namespace, path, node)
		node.Name = fullName
		if fullName != "" {
			c.register(node, fullName)
		}
		size, ok := jsonInt(obj["size"])
		if !ok || size < 0 {
			c.issue(CodeSchemaUnsupported, path+".size", "fixed \"size\" must be a non-negative integer")
		} else {
			node.Size = size
		}
		return node

	case "array":
		items, exists := obj["items"]
		if !exists {
			c.issue(CodeSchemaUnsupported, path+".items", "array schema missing \"items\"")
		}
		return &Node{
			Kind:  KindArray,
			Items: c.compile(items, namespace, path+".items", depth+1),
			Path:  path,
		}

	case "map":
		values, exists := obj["values"]
		if !exists {
			c.issue(CodeSchemaUnsupported, path+".values", "map schema missing \"values\"")
		}
		return &Node{
			Kind:   KindMap,
			Values: c.compile(values, namespace, path+".values", depth+1),
			Path:   path,
		}

	default:
		c.issue(CodeSchemaUnsupported, path, fmt.Sprintf("unsupported Avro type %q", typeName))
		return &Node{Kind: KindUnknown, Name: typeName, Path: path}
	}
}

// namedFullName resolves the fully qualified name of a named schema. It
// returns the full name and the explicitly declared namespace (if any).
func (c *schemaCompiler) namedFullName(obj map[string]any, inheritedNS, path string, node *Node) (string, string) {
	name, _ := obj["name"].(string)
	if name == "" {
		c.issue(CodeSchemaUnsupported, path,
			fmt.Sprintf("named schema (kind %d) requires a string \"name\"", node.Kind))
		return "", ""
	}
	explicitNS, _ := obj["namespace"].(string)
	if strings.Contains(name, ".") {
		return name, explicitNS
	}
	ns := explicitNS
	if ns == "" {
		ns = inheritedNS
	}
	if ns != "" {
		return ns + "." + name, explicitNS
	}
	return name, ""
}

func jsonInt(value any) (int64, bool) {
	switch v := value.(type) {
	case json.Number:
		n, err := v.Int64()
		if err != nil {
			return 0, false
		}
		return n, true
	case float64:
		if v != float64(int64(v)) {
			return 0, false
		}
		return int64(v), true
	case int64:
		return v, true
	case int:
		return int64(v), true
	default:
		return 0, false
	}
}

// canonicalKey returns a structural identity used to detect duplicate union
// branches after name resolution.
func canonicalKey(n *Node) string {
	if n == nil {
		return "<nil>"
	}
	switch n.Kind {
	case KindRef:
		if n.Target != nil {
			return canonicalKey(n.Target)
		}
		return "ref:" + n.Name
	case KindRecord, KindEnum, KindFixed:
		return "named:" + n.Name
	case KindArray:
		return "array<" + canonicalKey(n.Items) + ">"
	case KindMap:
		return "map<" + canonicalKey(n.Values) + ">"
	case KindUnion:
		parts := make([]string, 0, len(n.Branches))
		for _, b := range n.Branches {
			parts = append(parts, canonicalKey(b))
		}
		return "union<" + strings.Join(parts, "|") + ">"
	case KindUnknown:
		return "unknown:" + n.Name
	default:
		if name, ok := primitiveNames[n.Kind]; ok {
			return "primitive:" + name
		}
		return fmt.Sprintf("kind:%d", n.Kind)
	}
}

func (c *schemaCompiler) checkUnionBranches() {
	var walk func(n *Node)
	visited := map[*Node]bool{}
	walk = func(n *Node) {
		if n == nil {
			return
		}
		if visited[n] {
			return
		}
		visited[n] = true
		switch n.Kind {
		case KindUnion:
			seen := map[string]int{}
			for i, branch := range n.Branches {
				key := canonicalKey(branch)
				if first, dup := seen[key]; dup {
					c.issue(CodeUnionDuplicateBranch, fmt.Sprintf("%s[%d]", n.Path, i),
						fmt.Sprintf("union branches %d and %d have the same type %q",
							first, i, key))
				} else {
					seen[key] = i
				}
				walk(branch)
			}
		case KindRecord:
			for _, f := range n.Fields {
				walk(f.Type)
			}
		case KindArray:
			walk(n.Items)
		case KindMap:
			walk(n.Values)
		case KindRef:
			walk(n.Target)
		}
	}
	walk(c.rootOrFirst())
}

func (c *schemaCompiler) rootOrFirst() *Node {
	// The root node is retained by AnalyzeSchema; the compiler itself tracks
	// it through the first compile call via c.root.
	return c.root
}

// detectCycles runs DFS over the graph of named definitions. Edges include
// both resolved references and directly nested named definitions (the deep
// inline-record shape).
func (c *schemaCompiler) detectCycles() [][]string {
	color := map[*Node]int{} // 0=white, 1=gray, 2=black
	var stack []string
	var cycles [][]string

	var edgesOf func(named *Node) []*Node
	edgesOf = func(named *Node) []*Node {
		var edges []*Node
		visited := map[*Node]bool{}
		var walk func(n *Node)
		walk = func(n *Node) {
			if n == nil || visited[n] {
				return
			}
			visited[n] = true
			if n != named && (n.Kind == KindRecord || n.Kind == KindEnum || n.Kind == KindFixed) && n.Name != "" {
				if _, registered := c.registry[n.Name]; registered {
					edges = append(edges, n)
				}
			}
			switch n.Kind {
			case KindRef:
				if n.Target != nil {
					edges = append(edges, n.Target)
				}
			case KindRecord:
				for _, f := range n.Fields {
					walk(f.Type)
				}
			case KindUnion:
				for _, b := range n.Branches {
					walk(b)
				}
			case KindArray:
				walk(n.Items)
			case KindMap:
				walk(n.Values)
			}
		}
		walk(named)
		return edges
	}

	var dfs func(n *Node)
	dfs = func(n *Node) {
		color[n] = 1
		stack = append(stack, n.Name)
		for _, edge := range edgesOf(n) {
			if color[edge] == 0 {
				dfs(edge)
			} else if color[edge] == 1 {
				start := -1
				for i, name := range stack {
					if name == edge.Name {
						start = i
						break
					}
				}
				if start >= 0 {
					cycle := append([]string(nil), stack[start:]...)
					cycle = append(cycle, edge.Name)
					cycles = append(cycles, cycle)
				}
			}
		}
		stack = stack[:len(stack)-1]
		color[n] = 2
	}

	for _, named := range c.namedOrder {
		if color[named] == 0 {
			dfs(named)
		}
	}
	return cycles
}
