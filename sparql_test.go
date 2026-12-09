package sparql

import (
	"reflect"
	"strings"
	"testing"
)

const richScript = `BASE <http://example.org/base/>
PREFIX ex: <http://example.org/ns#>
PREFIX xsd: <http://www.w3.org/2001/XMLSchema#>
SELECT ?s ?name
WHERE {
  ?s ex:name "Alice\nO'Brien"@en ;
     ex:age 30 ;
     ex:esc ex:foo\-bar ;
     ex:dt "42"^^xsd:integer .
  OPTIONAL { ?s ex:friend ?f }
}
.
INSERT DATA { ex:a ex:b "v" } ;
DELETE WHERE { ?s ex:old ?o } ;
LOAD <http://example.org/data.ttl> ;
CLEAR GRAPH ex:g
`

func collectFull(t *testing.T, data string) []Event {
	t.Helper()
	events, err := CollectEvents([]byte(data))
	if err != nil {
		t.Fatalf("CollectEvents failed: %v", err)
	}
	return events
}

func collectWithChunks(t *testing.T, data string, chunkSize int) ([]Event, error) {
	t.Helper()
	collector := &CollectingHandler{}
	parser := NewParser(collector)
	raw := []byte(data)
	for offset := 0; offset < len(raw); offset += chunkSize {
		end := min(offset+chunkSize, len(raw))
		if _, err := parser.Write(raw[offset:end]); err != nil {
			return collector.Events, err
		}
	}
	err := parser.Close()
	return collector.Events, err
}

func TestArbitrarySplitEventEquivalence(t *testing.T) {
	want := collectFull(t, richScript)
	raw := []byte(richScript)

	for split := 1; split < len(raw); split++ {
		collector := &CollectingHandler{}
		parser := NewParser(collector)
		if _, err := parser.Write(raw[:split]); err != nil {
			t.Fatalf("split %d first chunk: %v", split, err)
		}
		if _, err := parser.Write(raw[split:]); err != nil {
			t.Fatalf("split %d second chunk: %v", split, err)
		}
		if err := parser.Close(); err != nil {
			t.Fatalf("split %d close: %v", split, err)
		}
		if !reflect.DeepEqual(collector.Events, want) {
			t.Fatalf("events differ for split at byte %d\nwant: %+v\ngot:  %+v", split, want, collector.Events)
		}
	}

	for _, size := range []int{1, 2, 3, 4, 7, 16, 32, 64, 4096} {
		got, err := collectWithChunks(t, richScript, size)
		if err != nil {
			t.Fatalf("chunk size %d: %v", size, err)
		}
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("events differ for chunk size %d", size)
		}
	}
}

func TestRichScriptSemanticEvents(t *testing.T) {
	events := collectFull(t, richScript)

	var base *Event
	var prefixes []Event
	var literal *Event
	var expanded *Event
	var subqueryStart, subqueryEnd *Event
	var statementStarts, statementEnds []Event
	var groupStarts, groupEnds []Event

	for i := range events {
		e := &events[i]
		switch e.Type {
		case EventBaseDecl:
			base = e
		case EventPrefixDecl:
			prefixes = append(prefixes, *e)
		case EventLiteral:
			if e.Language == "en" {
				literal = e
			}
			if e.DataType != "" {
				expanded = e
			}
		case EventSubqueryStart:
			subqueryStart = e
		case EventSubqueryEnd:
			subqueryEnd = e
		case EventStatementStart:
			statementStarts = append(statementStarts, *e)
		case EventStatementEnd:
			statementEnds = append(statementEnds, *e)
		case EventGroupStart:
			groupStarts = append(groupStarts, *e)
		case EventGroupEnd:
			groupEnds = append(groupEnds, *e)
		}
	}

	if base == nil || base.IRI != "http://example.org/base/" {
		t.Fatalf("missing/incorrect BASE event: %+v", base)
	}
	if len(prefixes) != 2 || prefixes[0].Prefix != "ex" || prefixes[0].IRI != "http://example.org/ns#" {
		t.Fatalf("prefix events incorrect: %+v", prefixes)
	}
	if literal == nil || literal.Value != "Alice\nO'Brien" || literal.Language != "en" {
		t.Fatalf("normalized language literal incorrect: %+v", literal)
	}
	if expanded == nil || expanded.Value != "42" || expanded.DataType != "http://www.w3.org/2001/XMLSchema#integer" {
		t.Fatalf("datatype literal expansion incorrect: %+v", expanded)
	}

	var foundLocalEscape bool
	for _, e := range events {
		if e.Type == EventPrefixedName && e.Local == "foo-bar" && e.IRI == "http://example.org/ns#foo-bar" {
			foundLocalEscape = true
		}
	}
	if !foundLocalEscape {
		t.Fatal("PN_LOCAL_ESC was not normalized and expanded")
	}

	if len(statementStarts) != 5 {
		t.Fatalf("expected 5 statement starts, got %d: %+v", len(statementStarts), statementStarts)
	}
	if len(statementEnds) != 5 {
		t.Fatalf("expected 5 statement ends, got %d: %+v", len(statementEnds), statementEnds)
	}
	if len(groupStarts) != len(groupEnds) || len(groupStarts) != 4 {
		t.Fatalf("unbalanced group events: %d starts %d ends", len(groupStarts), len(groupEnds))
	}
	if subqueryStart != nil || subqueryEnd != nil {
		t.Fatalf("rich script has no nested SELECT subquery; got %+v / %+v", subqueryStart, subqueryEnd)
	}
}

const nestedSubqueryScript = `PREFIX ex: <http://example.org/ns#>
SELECT ?x WHERE {
  ?x ex:p ?y .
  { SELECT ?y WHERE { ?y ex:q ?z } }
}
`

func TestNestedSubqueryBoundaries(t *testing.T) {
	events := collectFull(t, nestedSubqueryScript)
	var starts, ends []Event
	for _, e := range events {
		if e.Type == EventSubqueryStart {
			starts = append(starts, e)
		}
		if e.Type == EventSubqueryEnd {
			ends = append(ends, e)
		}
	}
	if len(starts) != 1 || starts[0].Statement != StatementSelect || starts[0].Span.Start.Offset != 73 {
		t.Fatalf("unexpected subquery starts: %+v", starts)
	}
	if len(ends) != 1 {
		t.Fatalf("unexpected subquery ends: %+v", ends)
	}
	if ends[0].Span.Start.Offset != starts[0].Span.Start.Offset || ends[0].Span.End.Offset <= starts[0].Span.Start.Offset {
		t.Fatalf("subquery end span does not wrap SELECT: start=%+v end=%+v", starts[0].Span, ends[0].Span)
	}

	want, err := CollectEvents([]byte(nestedSubqueryScript))
	if err != nil {
		t.Fatal(err)
	}
	for split := 1; split < len(nestedSubqueryScript); split++ {
		got, err := collectWithChunks(t, nestedSubqueryScript, split)
		if err != nil {
			t.Fatalf("split %d: %v", split, err)
		}
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("subquery events differ at split %d", split)
		}
	}
}

func TestCommentsDoNotInterruptDeclarations(t *testing.T) {
	script := "PREFIX # declaration comment\n" +
		"ex: <http://example.org/ns#> # namespace comment\n" +
		"SELECT # select comment\n* WHERE { ?s ex:p ?o } # graph comment\n"
	events, err := CollectEvents([]byte(script))
	if err != nil {
		t.Fatalf("parse with comments failed: %v", err)
	}
	var comments, prefixes int
	for _, e := range events {
		switch e.Type {
		case EventComment:
			comments++
		case EventPrefixDecl:
			prefixes++
			if e.Prefix != "ex" || e.IRI != "http://example.org/ns#" {
				t.Fatalf("bad prefix declaration after comments: %+v", e)
			}
		}
	}
	if comments < 4 || prefixes != 1 {
		t.Fatalf("comments=%d prefixes=%d events=%+v", comments, prefixes, events)
	}
	want := events
	raw := []byte(script)
	for split := 1; split < len(raw); split++ {
		got, err := collectWithChunks(t, script, split)
		if err != nil {
			t.Fatalf("chunk size %d: %v", split, err)
		}
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("comment events differ at chunk size %d", split)
		}
	}
}

func TestUnicodeEscapeGlobalAcrossTokensAndSplits(t *testing.T) {
	script := "P\\u0052EFIX ex: <http://example.org/ns#>\n" +
		"SELECT \\u002a WHERE { ?s ex:\\u0041 <http://example.org/\\u0042\\U00000043> }\n"
	events := collectFull(t, script)

	var sawPrefixDecl bool
	var sawStar bool
	var sawEscapedLocal bool
	var iri string
	for _, e := range events {
		switch e.Type {
		case EventPrefixDecl:
			sawPrefixDecl = e.Prefix == "ex" && e.IRI == "http://example.org/ns#"
		case EventPunctuation:
			if e.Text == "*" && e.Span.Start.Offset == 48 {
				sawStar = true
			}
		case EventPrefixedName:
			if e.Local == "A" && e.IRI == "http://example.org/ns#A" {
				sawEscapedLocal = true
			}
		case EventIRI:
			if e.IRI == "http://example.org/BC" {
				iri = e.IRI
			}
		}
	}
	if !sawPrefixDecl {
		t.Fatalf("escaped PREFIX keyword not recognized: %+v", events)
	}
	if !sawStar {
		t.Fatalf("escaped '*' punctuation not emitted at original escape start: %+v", events)
	}
	if !sawEscapedLocal {
		t.Fatalf("escaped PN local letter not normalized: %+v", events)
	}
	if iri != "http://example.org/BC" {
		t.Fatalf("escaped IRI content incorrect: %q", iri)
	}

	want := events
	raw := []byte(script)
	for split := 1; split < len(raw); split++ {
		got, err := collectWithChunks(t, script, split)
		if err != nil {
			t.Fatalf("split %d parse error: %v", split, err)
		}
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("escape events differ at split %d", split)
		}
	}
}

func TestFourQuoteFormsAndSplitEquivalence(t *testing.T) {
	scripts := []string{
		`"short double with \u0041 and escaped \"quote"`,
		`'short single with \u0041 and escaped \'quote'`,
		`"""long
double line
with ""two quotes"" and \u0041"""`,
		"'''long\nsingle\nwith ''two'' quotes'''",
		`""""""`,
		"''''''",
	}
	for _, script := range scripts {
		want := collectFull(t, script)
		if len(want) == 0 {
			t.Fatalf("no events for %q", script)
		}
		var literal *Event
		for i := range want {
			if want[i].Type == EventLiteral {
				literal = &want[i]
			}
		}
		if literal == nil {
			t.Fatalf("missing literal for %q: %+v", script, want)
		}
		raw := []byte(script)
		for split := 1; split < len(raw); split++ {
			collector := &CollectingHandler{}
			parser := NewParser(collector)
			if _, err := parser.Write(raw[:split]); err != nil {
				t.Fatalf("%q split %d first: %v", script, split, err)
			}
			if _, err := parser.Write(raw[split:]); err != nil {
				t.Fatalf("%q split %d second: %v", script, split, err)
			}
			if err := parser.Close(); err != nil {
				t.Fatalf("%q split %d close: %v", script, split, err)
			}
			if !reflect.DeepEqual(collector.Events, want) {
				t.Fatalf("%q events differ at split %d", script, split)
			}
		}
	}
}

func TestErrorCategoriesAndPositions(t *testing.T) {
	tests := []struct {
		name   string
		script string
		kind   ErrorKind
		line   int
		column int
		offset int64
	}{
		{
			name:   "invalid hex escape",
			script: "SELECT \\u12ZZ WHERE {}",
			kind:   ErrInvalidEscape,
			line:   1, column: 12, offset: 11,
		},
		{
			name:   "invalid surrogate escape",
			script: `"\uD800"`,
			kind:   ErrInvalidEscape,
			line:   1, column: 2, offset: 1,
		},
		{
			name:   "invalid IRI character",
			script: "<http://example.org/a b>",
			kind:   ErrInvalidIRI,
			line:   1, column: 22, offset: 21,
		},
		{
			name:   "unterminated double",
			script: "\"abc\nnext line",
			kind:   ErrUnterminatedLiteral,
			line:   1, column: 1, offset: 0,
		},
		{
			name: "unterminated triple",
			script: `"""abc
next`,
			kind: ErrUnterminatedLiteral,
			line: 1, column: 1, offset: 0,
		},
		{
			name:   "unknown prefix",
			script: "SELECT missing:name WHERE {}",
			kind:   ErrUnknownPrefix,
			line:   1, column: 8, offset: 7,
		},
		{
			name:   "unclosed brace",
			script: "SELECT ?x WHERE { ?x <http://example.org/a> ",
			kind:   ErrUnbalanced,
			line:   1, column: 17, offset: 16,
		},
		{
			name:   "unexpected close",
			script: "SELECT ?x }",
			kind:   ErrUnbalanced,
			line:   1, column: 11, offset: 10,
		},
		{
			name:   "bad prefix declaration",
			script: "PREFIX ex",
			kind:   ErrSyntax,
			line:   1, column: 8, offset: 7,
		},
		{
			name:   "invalid utf8",
			script: "\"a\xffb\"",
			kind:   ErrInvalidUTF8,
			line:   1, column: 3, offset: 2,
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			_, err := CollectEvents([]byte(tc.script))
			if err == nil {
				t.Fatal("expected error, got nil")
			}
			pe, ok := AsParseError(err)
			if !ok {
				t.Fatalf("expected *ParseError, got %T: %v", err, err)
			}
			if pe.Kind != tc.kind {
				t.Fatalf("kind=%s want %s (message=%s pos=%s)", pe.Kind, tc.kind, pe.Message, pe.Pos)
			}
			if tc.line != 0 && (pe.Pos.Line != tc.line || pe.Pos.Column != tc.column || pe.Pos.Offset != tc.offset) {
				t.Fatalf("position=%s want line=%d column=%d offset=%d; message=%q",
					pe.Pos, tc.line, tc.column, tc.offset, pe.Message)
			}
			if strings.Contains(err.Error(), "panic") {
				t.Fatalf("error mentions panic: %v", err)
			}

			raw := []byte(tc.script)
			var first *ParseError
			for split := 1; split < len(raw); split++ {
				collector := &CollectingHandler{}
				parser := NewParser(collector)
				_, err1 := parser.Write(raw[:split])
				_, err2 := parser.Write(raw[split:])
				errClose := parser.Close()
				err = firstNonNilError(err1, err2, errClose)
				if err == nil {
					t.Fatalf("split %d expected error", split)
				}
				splitPE, ok := AsParseError(err)
				if !ok {
					t.Fatalf("split %d non-ParseError: %T %v", split, err, err)
				}
				if splitPE.Kind != pe.Kind || splitPE.Pos != pe.Pos {
					t.Fatalf("split %d error mismatch: got %s at %s, want %s at %s",
						split, splitPE.Kind, splitPE.Pos, pe.Kind, pe.Pos)
				}
				if first == nil {
					first = splitPE
				}
			}
		})
	}
}

func firstNonNilError(errs ...error) error {
	for _, err := range errs {
		if err != nil {
			return err
		}
	}
	return nil
}

func TestRawUTF8LiteralsAndSplitEquivalence(t *testing.T) {
	script := "PREFIX ex: <http://example.org/ns#>\n" +
		`SELECT "café"@fr WHERE { ?s ex:name "日本語" }` + "\n"
	want := collectFull(t, script)

	var languageLiteral, unicodeLiteral *Event
	for i := range want {
		e := &want[i]
		if e.Type != EventLiteral {
			continue
		}
		if e.Language == "fr" {
			languageLiteral = e
		}
		if e.Value == "日本語" {
			unicodeLiteral = e
		}
	}
	if languageLiteral == nil || languageLiteral.Value != "café" {
		t.Fatalf("Unicode language literal incorrect: %+v", languageLiteral)
	}
	if unicodeLiteral == nil {
		t.Fatalf("Unicode literal not normalized: %+v", want)
	}

	raw := []byte(script)
	for split := 1; split < len(raw); split++ {
		got, err := collectWithChunks(t, script, split)
		if err != nil {
			t.Fatalf("chunk size %d: %v", split, err)
		}
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("UTF-8 events differ at chunk size %d", split)
		}
	}
}

func TestNoPanicOnRandomFragments(t *testing.T) {
	seeds := []string{
		"\\u", "\\U", "'''", `"""`, "PREFIX", "ex:", "{", "}", "[", "]", "^^", "@en-",
		"<http://", "?x", "$y", ";", ".", "SELECT", "INSERT DATA",
	}
	for _, seed := range seeds {
		for split := 0; split <= len(seed); split++ {
			parser := NewParser(&CollectingHandler{})
			if _, err := parser.Write([]byte(seed[:split])); err != nil {
				continue
			}
			if _, err := parser.Write([]byte(seed[split:])); err != nil {
				continue
			}
			_ = parser.Close()
		}
	}
}
