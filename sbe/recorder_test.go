package sbe_test

import "formal.local/w10b3-2a083e87ec/sbe"

// RecordedEvent is the test-local sequence representation.
type RecordedEvent struct {
	Kind      sbe.EventKind
	Offset    int64
	EndOffset int64
	Frame     sbe.Frame
	Field     sbe.FieldEvent
	Group     sbe.GroupEvent
	Skip      sbe.ExtensionEvent
	Var       sbe.VarEvent
}

type recordingHandler struct {
	sbe.BaseHandler
	events []RecordedEvent
}

func (h *recordingHandler) OnMessage(frame *sbe.Frame) error {
	h.events = append(h.events, RecordedEvent{
		Kind:   sbe.EventMessage,
		Offset: frame.Offset,
		Frame:  *frame,
	})
	return nil
}

func (h *recordingHandler) OnMessageEnd(frame *sbe.Frame, endOffset int64) error {
	h.events = append(h.events, RecordedEvent{
		Kind:      sbe.EventMessageEnd,
		Offset:    endOffset,
		EndOffset: endOffset,
		Frame:     *frame,
	})
	return nil
}

func (h *recordingHandler) OnField(field *sbe.FieldEvent) error {
	h.events = append(h.events, RecordedEvent{
		Kind:   sbe.EventField,
		Offset: field.Offset,
		Field:  field.Clone(),
	})
	return nil
}

func (h *recordingHandler) OnGroup(group *sbe.GroupEvent) error {
	h.events = append(h.events, RecordedEvent{
		Kind:   sbe.EventGroup,
		Offset: group.Offset,
		Group:  *group,
	})
	return nil
}

func (h *recordingHandler) OnExtension(extension *sbe.ExtensionEvent) error {
	h.events = append(h.events, RecordedEvent{
		Kind:   sbe.EventExtension,
		Offset: extension.Offset,
		Skip:   *extension,
	})
	return nil
}

func (h *recordingHandler) OnVarData(data *sbe.VarEvent) error {
	h.events = append(h.events, RecordedEvent{
		Kind:   sbe.EventVarData,
		Offset: data.LengthOffset,
		Var:    data.Clone(),
	})
	return nil
}
