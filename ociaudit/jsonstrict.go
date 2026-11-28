package ociaudit

import (
	"bytes"
	"encoding/json"
	"io"
)

// decodeStrictJSON 以严格模式解析 JSON：
//   - 拒绝对象内重复键（防止重复键混淆攻击）；
//   - 拒绝未知字段（由 DisallowUnknownFields 负责）；
//   - 拒绝尾随数据与多次 JSON 文档；
//   - 拒绝空输入。
//
// subject 用于在违例中定位具体文件（如 index.json、manifest digest）。
func decodeStrictJSON(data []byte, v any, subject string) error {
	if len(bytes.TrimSpace(data)) == 0 {
		return violation(ViolationInvalidJSON, subject, "empty JSON document")
	}
	if err := rejectDuplicateKeys(data, subject); err != nil {
		return err
	}

	dec := json.NewDecoder(bytes.NewReader(data))
	dec.DisallowUnknownFields()
	if err := dec.Decode(v); err != nil {
		if isUnknownFieldErr(err) {
			return violation(ViolationUnknownJSONField, subject, err.Error())
		}
		return violation(ViolationInvalidJSON, subject, err.Error())
	}
	var extra json.RawMessage
	if err := dec.Decode(&extra); err != io.EOF {
		if err == nil {
			return violation(ViolationInvalidJSON, subject, "unexpected trailing data after JSON document")
		}
		return violation(ViolationInvalidJSON, subject, err.Error())
	}
	return nil
}

func isUnknownFieldErr(err error) bool {
	// 标准库对未知字段返回的错误以该固定前缀开头。
	return bytes.HasPrefix([]byte(err.Error()), []byte("json: unknown field"))
}

// decodeLenientJSON 解析 JSON 但容忍未知字段；仍然拒绝重复键（由调用方
// 预先执行 rejectDuplicateKeys）、空输入与尾随数据。
func decodeLenientJSON(data []byte, v any, subject string) error {
	if len(bytes.TrimSpace(data)) == 0 {
		return violation(ViolationInvalidJSON, subject, "empty JSON document")
	}
	dec := json.NewDecoder(bytes.NewReader(data))
	if err := dec.Decode(v); err != nil {
		return violation(ViolationInvalidJSON, subject, err.Error())
	}
	var extra json.RawMessage
	if err := dec.Decode(&extra); err != io.EOF {
		if err == nil {
			return violation(ViolationInvalidJSON, subject, "unexpected trailing data after JSON document")
		}
		return violation(ViolationInvalidJSON, subject, err.Error())
	}
	return nil
}

// rejectDuplicateKeys 通过递归 Token 扫描，验证任意深度对象中不存在重复键。
// json.Decoder.Token() 会自动跳过逗号与冒号，数组中的字符串是值而非键，
// 因此只有 validateValue 在对象上下文中显式请求的字符串才会被当作键。
func rejectDuplicateKeys(data []byte, subject string) (retErr error) {
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.UseNumber()

	var validateValue func() error
	validateValue = func() error {
		tok, err := dec.Token()
		if err != nil {
			if err == io.EOF {
				return violation(ViolationInvalidJSON, subject, "unexpected end of JSON input")
			}
			return violation(ViolationInvalidJSON, subject, err.Error())
		}
		delim, ok := tok.(json.Delim)
		if !ok {
			return nil // 标量值
		}
		switch delim {
		case '{':
			seen := make(map[string]struct{})
			for dec.More() {
				keyTok, err := dec.Token()
				if err != nil {
					return violation(ViolationInvalidJSON, subject, err.Error())
				}
				key, ok := keyTok.(string)
				if !ok {
					return violation(ViolationInvalidJSON, subject, "object key is not a string")
				}
				if _, dup := seen[key]; dup {
					return violationf(ViolationDuplicateJSONKey, subject, "duplicated object key %q", key)
				}
				seen[key] = struct{}{}
				if err := validateValue(); err != nil {
					return err
				}
			}
			if _, err := dec.Token(); err != nil { // 消费 '}'
				return violation(ViolationInvalidJSON, subject, err.Error())
			}
		case '[':
			for dec.More() {
				if err := validateValue(); err != nil {
					return err
				}
			}
			if _, err := dec.Token(); err != nil { // 消费 ']'
				return violation(ViolationInvalidJSON, subject, err.Error())
			}
		default:
			return violation(ViolationInvalidJSON, subject, "unexpected JSON delimiter "+string(delim))
		}
		return nil
	}

	if err := validateValue(); err != nil {
		return err
	}
	if _, err := dec.Token(); err != io.EOF {
		return violation(ViolationInvalidJSON, subject, "unexpected trailing data after JSON document")
	}
	return nil
}
