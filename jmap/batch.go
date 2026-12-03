package jmap

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"sync"
)

const (
	ErrorInvalidRequest         = "invalidRequest"
	ErrorInvalidArguments       = "invalidArguments"
	ErrorUnknownMethod          = "unknownMethod"
	ErrorInvalidResultReference = "invalidResultReference"
	ErrorServerFail             = "serverFail"
	ErrorAccountNotFound        = "accountNotFound"
	ErrorNotFound               = "notFound"
	ErrorStateMismatch          = "stateMismatch"
	ErrorCannotCalculateChanges = "cannotCalculateChanges"
)

// ErrorObject is the JMAP method-level error arguments object.
type ErrorObject struct {
	Type        string `json:"type"`
	Description string `json:"description,omitempty"`
}

// ProtocolError carries a JMAP error type while remaining a normal Go error.
type ProtocolError struct {
	Type        string
	Description string
}

func NewProtocolError(kind string, format string, args ...any) *ProtocolError {
	return &ProtocolError{Type: kind, Description: fmt.Sprintf(format, args...)}
}

func (e *ProtocolError) Error() string {
	if e.Description == "" {
		return e.Type
	}
	return e.Type + ": " + e.Description
}

// JMAPErrorType returns the protocol error type for errors produced by this
// package. Unknown errors are mapped to serverFail by the executor.
func JMAPErrorType(err error) string {
	var protocolErr *ProtocolError
	if errors.As(err, &protocolErr) && protocolErr.Type != "" {
		return protocolErr.Type
	}
	return ErrorServerFail
}

// Request is a JMAP request object. MethodCalls uses the wire array form
// [name, arguments, clientId].
type Request struct {
	Using       []string `json:"using,omitempty"`
	MethodCalls []Call   `json:"methodCalls"`
}

// Call is one ordered JMAP method call.
type Call struct {
	Name      string
	Arguments json.RawMessage
	ID        string
}

func (c Call) MarshalJSON() ([]byte, error) {
	arguments := c.Arguments
	if len(bytes.TrimSpace(arguments)) == 0 {
		arguments = json.RawMessage(`{}`)
	}
	return json.Marshal([]any{c.Name, json.RawMessage(arguments), c.ID})
}

func (c *Call) UnmarshalJSON(data []byte) error {
	var wire []json.RawMessage
	if err := json.Unmarshal(data, &wire); err != nil {
		return err
	}
	if len(wire) != 3 {
		return fmt.Errorf("JMAP method call must contain exactly [name, arguments, id], got %d items", len(wire))
	}
	if err := json.Unmarshal(wire[0], &c.Name); err != nil {
		return fmt.Errorf("invalid method name: %w", err)
	}
	if len(bytes.TrimSpace(wire[1])) == 0 {
		c.Arguments = json.RawMessage(`{}`)
	} else {
		c.Arguments = append(json.RawMessage(nil), wire[1]...)
	}
	if err := json.Unmarshal(wire[2], &c.ID); err != nil {
		return fmt.Errorf("invalid method call id: %w", err)
	}
	return nil
}

// MethodResponse is one JMAP method response in wire array form.
type MethodResponse struct {
	Name      string
	Arguments any
	CallID    string
}

func (r MethodResponse) MarshalJSON() ([]byte, error) {
	arguments := r.Arguments
	if arguments == nil {
		arguments = map[string]any{}
	}
	return json.Marshal([]any{r.Name, arguments, r.CallID})
}

func (r *MethodResponse) UnmarshalJSON(data []byte) error {
	var wire []json.RawMessage
	if err := json.Unmarshal(data, &wire); err != nil {
		return err
	}
	if len(wire) != 3 {
		return fmt.Errorf("JMAP method response must contain exactly [name, arguments, id], got %d items", len(wire))
	}
	if err := json.Unmarshal(wire[0], &r.Name); err != nil {
		return err
	}
	if err := json.Unmarshal(wire[1], &r.Arguments); err != nil {
		return err
	}
	return json.Unmarshal(wire[2], &r.CallID)
}

// BatchResponse is the top-level JMAP response object produced by Execute.
type BatchResponse struct {
	MethodResponses []MethodResponse `json:"methodResponses"`
}

// CallContext is passed to a registered method handler after all ResultReferences
// in Call.Arguments have been resolved.
type CallContext struct {
	Context context.Context
	Call    Call
	Index   int
	Request *Request
}

func (c *CallContext) DecodeArgs(target any) error {
	return json.Unmarshal(c.Call.Arguments, target)
}

func (c *CallContext) ArgsMap() (map[string]any, error) {
	args := map[string]any{}
	if len(bytes.TrimSpace(c.Call.Arguments)) == 0 {
		return args, nil
	}
	if err := json.Unmarshal(c.Call.Arguments, &args); err != nil {
		return nil, err
	}
	if args == nil {
		args = map[string]any{}
	}
	return args, nil
}

// HandlerFunc executes one resolved JMAP method call.
type HandlerFunc func(ctx *CallContext) (any, error)

// Executor runs ordered JMAP batches and resolves references between calls.
type Executor struct {
	mu       sync.RWMutex
	handlers map[string]HandlerFunc
}

func NewExecutor() *Executor {
	return &Executor{handlers: make(map[string]HandlerFunc)}
}

// Register installs or replaces a handler for a JMAP method name.
func (e *Executor) Register(name string, handler HandlerFunc) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.handlers[name] = handler
}

func (e *Executor) handler(name string) HandlerFunc {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.handlers[name]
}

// Execute runs every call in request order. Method-level failures become
// "error" responses and do not prevent later independent calls from running.
func (e *Executor) Execute(ctx context.Context, request *Request) []MethodResponse {
	if ctx == nil {
		ctx = context.Background()
	}
	if request == nil {
		return []MethodResponse{}
	}
	responses := make([]MethodResponse, 0, len(request.MethodCalls))
	for index, call := range request.MethodCalls {
		response := e.executeOne(ctx, request, index, call, responses)
		responses = append(responses, response)
	}
	return responses
}

// ExecuteJSON decodes a complete JMAP request, executes it, and encodes the
// BatchResponse. Malformed request JSON is returned as a Go error.
func (e *Executor) ExecuteJSON(ctx context.Context, payload []byte) ([]byte, error) {
	var request Request
	if err := json.Unmarshal(payload, &request); err != nil {
		return nil, err
	}
	response := BatchResponse{MethodResponses: e.Execute(ctx, &request)}
	return json.Marshal(response)
}

// ServeHTTP exposes the executor as a JMAP JSON POST endpoint.
func (e *Executor) ServeHTTP(writer http.ResponseWriter, request *http.Request) {
	if request.Method != http.MethodPost {
		writer.Header().Set("Allow", http.MethodPost)
		http.Error(writer, "JMAP endpoint requires POST", http.StatusMethodNotAllowed)
		return
	}

	var jmapRequest Request
	decoder := json.NewDecoder(request.Body)
	if err := decoder.Decode(&jmapRequest); err != nil {
		writer.Header().Set("Content-Type", "application/json; charset=utf-8")
		writer.WriteHeader(http.StatusBadRequest)
		_ = json.NewEncoder(writer).Encode(ErrorObject{
			Type:        ErrorInvalidRequest,
			Description: "invalid JMAP request JSON: " + err.Error(),
		})
		return
	}

	response := BatchResponse{MethodResponses: e.Execute(request.Context(), &jmapRequest)}
	writer.Header().Set("Content-Type", "application/json; charset=utf-8")
	writer.WriteHeader(http.StatusOK)
	_ = json.NewEncoder(writer).Encode(response)
}

func (e *Executor) executeOne(
	ctx context.Context,
	request *Request,
	index int,
	call Call,
	prior []MethodResponse,
) MethodResponse {
	handler := e.handler(call.Name)
	if handler == nil {
		return errorResponse(call.ID, ErrorUnknownMethod, "no handler registered for method "+call.Name)
	}

	argumentsValue, err := decodeJSONValue(call.Arguments)
	if err != nil {
		return errorResponse(call.ID, ErrorInvalidArguments, "arguments are not valid JSON: "+err.Error())
	}

	resolved, err := ResolveReferences(argumentsValue, prior)
	if err != nil {
		errorKind := ErrorInvalidResultReference
		var protocolErr *ProtocolError
		if errors.As(err, &protocolErr) && protocolErr.Type != "" {
			errorKind = protocolErr.Type
		}
		return errorResponse(call.ID, errorKind, err.Error())
	}
	resolvedArguments, err := json.Marshal(resolved)
	if err != nil {
		return errorResponse(call.ID, ErrorServerFail, "cannot encode resolved arguments: "+err.Error())
	}
	effectiveCall := Call{
		Name:      call.Name,
		Arguments: resolvedArguments,
		ID:        call.ID,
	}

	callContext := &CallContext{
		Context: ctx,
		Call:    effectiveCall,
		Index:   index,
		Request: request,
	}

	var result any
	var handlerErr error
	func() {
		defer func() {
			if recovered := recover(); recovered != nil {
				handlerErr = fmt.Errorf("method handler panic: %v", recovered)
			}
		}()
		result, handlerErr = handler(callContext)
	}()
	if handlerErr != nil {
		errorResponse := responseForError(call.ID, handlerErr)
		normalizedError, normalizeErr := normalizeJSONValue(errorResponse.Arguments)
		if normalizeErr == nil {
			errorResponse.Arguments = normalizedError
		}
		return errorResponse
	}

	normalized, err := normalizeJSONValue(result)
	if err != nil {
		return errorResponse(call.ID, ErrorServerFail, "handler result is not JSON-serializable: "+err.Error())
	}
	return MethodResponse{Name: call.Name, Arguments: normalized, CallID: call.ID}
}

func errorResponse(callID, kind, description string) MethodResponse {
	arguments := map[string]any{"type": kind}
	if description != "" {
		arguments["description"] = description
	}
	return MethodResponse{
		Name:      "error",
		Arguments: arguments,
		CallID:    callID,
	}
}

func responseForError(callID string, err error) MethodResponse {
	var protocolErr *ProtocolError
	if errors.As(err, &protocolErr) && protocolErr.Type != "" {
		return errorResponse(callID, protocolErr.Type, protocolErr.Description)
	}
	return errorResponse(callID, ErrorServerFail, err.Error())
}

func decodeJSONValue(raw json.RawMessage) (any, error) {
	var value any
	if len(bytes.TrimSpace(raw)) == 0 {
		return map[string]any{}, nil
	}
	if err := json.Unmarshal(raw, &value); err != nil {
		return nil, err
	}
	if value == nil {
		return map[string]any{}, nil
	}
	return value, nil
}

func normalizeJSONValue(value any) (any, error) {
	if value == nil {
		return nil, nil
	}
	raw, err := json.Marshal(value)
	if err != nil {
		return nil, err
	}
	var normalized any
	if err := json.Unmarshal(raw, &normalized); err != nil {
		return nil, err
	}
	return normalized, nil
}
