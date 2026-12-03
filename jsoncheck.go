package sbomguard

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"strings"
	"unicode/utf8"
)

type jsonPreflight struct {
	dec      *json.Decoder
	maxDepth int
	findings []Finding
}

func preflightJSON(data []byte, maxDepth int) []Finding {
	scanner := &jsonPreflight{
		dec:      json.NewDecoder(bytes.NewReader(data)),
		maxDepth: maxDepth,
	}
	scanner.dec.UseNumber()

	token, err := scanner.dec.Token()
	if err != nil {
		scanner.syntaxFinding("", err)
		return scanner.findings
	}
	delim, ok := token.(json.Delim)
	if !ok {
		scanner.add(CodeJSONSyntax, "", "top-level JSON value must be an object", "")
		return scanner.findings
	}

	switch delim {
	case '{':
		scanner.scanObject("", 1)
	case '[':
		scanner.add(CodeJSONSyntax, "", "top-level JSON value must be an object", "")
	default:
		scanner.add(CodeJSONSyntax, "", "top-level JSON value must be an object", "")
	}
	if hasFatalPreflight(scanner.findings) {
		return scanner.findings
	}

	if token, err := scanner.dec.Token(); err != nil {
		if err != io.EOF {
			if isTrailingSyntaxError(err) {
				scanner.add(CodeJSONTrailingData, "", "non-whitespace data follows the JSON document", err.Error())
			}
		}
	} else {
		scanner.add(CodeJSONTrailingData, "", "more than one JSON value was supplied", fmt.Sprintf("unexpected token %v", token))
	}
	return scanner.findings
}

func (s *jsonPreflight) scanValue(path string, depth int) {
	token, err := s.dec.Token()
	if err != nil {
		s.syntaxFinding(path, err)
		return
	}
	switch value := token.(type) {
	case json.Delim:
		switch value {
		case '{':
			s.scanObject(path, depth+1)
		case '[':
			s.scanArray(path, depth+1)
		default:
			s.add(CodeJSONSyntax, path, "unexpected closing delimiter", string(value))
		}
	case string:
		s.checkString(path, value)
	}
}

func (s *jsonPreflight) scanObject(path string, depth int) {
	if depth > s.maxDepth {
		s.add(CodeJSONDepthExceeded, path,
			fmt.Sprintf("maximum JSON nesting depth %d exceeded", s.maxDepth), "")
		return
	}

	seen := make(map[string]string)
	for {
		token, err := s.dec.Token()
		if err != nil {
			s.syntaxFinding(path, err)
			return
		}
		if delim, ok := token.(json.Delim); ok && delim == '}' {
			return
		}
		keyToken, ok := token.(string)
		if !ok {
			s.add(CodeJSONSyntax, path, "object key must be a string", fmt.Sprintf("%v", token))
			return
		}
		s.checkString(path, keyToken)
		keyPath := path + "/" + escapeJSONPointer(keyToken)
		canonical := strings.ToLower(keyToken)
		if previous, exists := seen[canonical]; exists {
			message := fmt.Sprintf("duplicate object key (case-normalized collision with %q)", previous)
			if previous == keyToken {
				message = "duplicate object key"
			}
			s.add(CodeJSONDuplicateKey, keyPath, message, keyToken)
		} else {
			seen[canonical] = keyToken
		}

		s.scanValue(keyPath, depth)
		if len(s.findings) > 0 && hasFatalPreflight(s.findings) {
			return
		}
	}
}

func (s *jsonPreflight) scanArray(path string, depth int) {
	if depth > s.maxDepth {
		s.add(CodeJSONDepthExceeded, path,
			fmt.Sprintf("maximum JSON nesting depth %d exceeded", s.maxDepth), "")
		return
	}
	for index := 0; ; index++ {
		token, err := s.dec.Token()
		if err != nil {
			s.syntaxFinding(path, err)
			return
		}
		if delim, ok := token.(json.Delim); ok && delim == ']' {
			return
		}

		childPath := fmt.Sprintf("%s/%d", path, index)
		switch value := token.(type) {
		case json.Delim:
			switch value {
			case '{':
				s.scanObject(childPath, depth+1)
			case '[':
				s.scanArray(childPath, depth+1)
			default:
				s.add(CodeJSONSyntax, childPath, "unexpected closing delimiter", string(value))
			}
		case string:
			s.checkString(childPath, value)
		}
		if len(s.findings) > 0 && hasFatalPreflight(s.findings) {
			return
		}
	}
}

func (s *jsonPreflight) checkString(path, value string) {
	if !utf8.ValidString(value) {
		s.add(CodeJSONSyntax, path, "string contains invalid UTF-8", "")
		return
	}
	for _, r := range value {
		if isBidiControl(r) {
			s.add(CodeJSONBidiControl, path,
				"forbidden Unicode bidirectional/format control character",
				fmt.Sprintf("U+%04X", r))
			return
		}
	}
}

func isBidiControl(r rune) bool {
	switch {
	case r == 0x061C: // Arabic letter mark
		return true
	case r >= 0x200B && r <= 0x200F: // zero-width and LRM/RLM
		return true
	case r >= 0x202A && r <= 0x202E: // embedding/override controls
		return true
	case r >= 0x2060 && r <= 0x206F: // word joiner and directional isolates
		return true
	case r == 0xFEFF: // zero-width no-break space / BOM
		return true
	default:
		return false
	}
}

func (s *jsonPreflight) syntaxFinding(path string, err error) {
	s.add(CodeJSONSyntax, path, "invalid JSON token stream", err.Error())
}

func (s *jsonPreflight) add(code, path, message, evidence string) {
	s.findings = append(s.findings, Finding{
		Code: code, Severity: SeverityError, Path: path,
		Message: message, Evidence: evidence,
	})
}

func hasFatalPreflight(findings []Finding) bool {
	for _, finding := range findings {
		switch finding.Code {
		case CodeJSONSyntax, CodeJSONDepthExceeded:
			return true
		}
	}
	return false
}

func isTrailingSyntaxError(err error) bool {
	return err != nil && err != io.EOF
}

func escapeJSONPointer(value string) string {
	value = strings.ReplaceAll(value, "~", "~0")
	return strings.ReplaceAll(value, "/", "~1")
}
