package pgstream

// CloneEvent returns an independent copy of event and all byte slices it
// references. String values are immutable and can share storage.
func CloneEvent(event Event) Event {
	cloned := event
	if event.Initial != nil {
		initial := *event.Initial
		if event.Initial.Parameters != nil {
			initial.Parameters = append([]KeyValue(nil), event.Initial.Parameters...)
		}
		cloned.Initial = &initial
	}
	if event.Message != nil {
		cloned.Message = cloneMessage(event.Message)
	}
	if event.Kind == EventRow {
		cloned.Row = cloneRow(event.Row)
	}
	return cloned
}

func cloneBytes(input []byte) []byte {
	if input == nil {
		return nil
	}
	output := make([]byte, len(input))
	copy(output, input)
	return output
}

func cloneRow(row Row) Row {
	cloned := row
	if row.Columns != nil {
		cloned.Columns = make([]Column, len(row.Columns))
		for i, column := range row.Columns {
			column.Value = cloneBytes(column.Value)
			cloned.Columns[i] = column
		}
	}
	return cloned
}

func cloneMessage(message *Message) *Message {
	cloned := *message

	if message.Parse != nil {
		parsed := *message.Parse
		parsed.ParameterOIDs = append([]uint32(nil), message.Parse.ParameterOIDs...)
		cloned.Parse = &parsed
	}
	if message.Bind != nil {
		bind := *message.Bind
		bind.ParameterFormats = append([]int16(nil), message.Bind.ParameterFormats...)
		bind.ResultFormats = append([]int16(nil), message.Bind.ResultFormats...)
		if message.Bind.Parameters != nil {
			bind.Parameters = make([]BindParameter, len(message.Bind.Parameters))
			for i, parameter := range message.Bind.Parameters {
				parameter.Value = cloneBytes(parameter.Value)
				bind.Parameters[i] = parameter
			}
		}
		cloned.Bind = &bind
	}
	if message.FunctionCall != nil {
		call := *message.FunctionCall
		call.ArgumentFormats = append([]int16(nil), message.FunctionCall.ArgumentFormats...)
		if message.FunctionCall.Arguments != nil {
			call.Arguments = make([]BindParameter, len(message.FunctionCall.Arguments))
			for i, argument := range message.FunctionCall.Arguments {
				argument.Value = cloneBytes(argument.Value)
				call.Arguments[i] = argument
			}
		}
		cloned.FunctionCall = &call
	}
	if message.RowDescription != nil {
		description := *message.RowDescription
		description.Columns = append([]ColumnDescription(nil), message.RowDescription.Columns...)
		cloned.RowDescription = &description
	}
	if message.ErrorNotice != nil {
		notice := *message.ErrorNotice
		notice.Fields = append([]ErrorField(nil), message.ErrorNotice.Fields...)
		cloned.ErrorNotice = &notice
	}
	if message.Authentication != nil {
		auth := *message.Authentication
		auth.Mechanisms = append([]string(nil), message.Authentication.Mechanisms...)
		auth.Data = cloneBytes(message.Authentication.Data)
		cloned.Authentication = &auth
	}
	if message.ParameterDescription != nil {
		description := *message.ParameterDescription
		description.ParameterOIDs = append([]uint32(nil), message.ParameterDescription.ParameterOIDs...)
		cloned.ParameterDescription = &description
	}
	if message.CopyResponse != nil {
		response := *message.CopyResponse
		response.ColumnFormats = append([]int16(nil), message.CopyResponse.ColumnFormats...)
		cloned.CopyResponse = &response
	}
	if message.CopyData != nil {
		copyData := *message.CopyData
		copyData.Data = cloneBytes(message.CopyData.Data)
		cloned.CopyData = &copyData
	}
	if message.Unknown != nil {
		unknown := *message.Unknown
		unknown.Payload = cloneBytes(message.Unknown.Payload)
		cloned.Unknown = &unknown
	}

	// String-only message bodies are copied by value; their strings are
	// immutable and do not alias parser memory.
	if message.Query != nil {
		query := *message.Query
		cloned.Query = &query
	}
	if message.Describe != nil {
		described := *message.Describe
		cloned.Describe = &described
	}
	if message.Execute != nil {
		executed := *message.Execute
		cloned.Execute = &executed
	}
	if message.ParameterStatus != nil {
		status := *message.ParameterStatus
		cloned.ParameterStatus = &status
	}
	if message.BackendKeyData != nil {
		keyData := *message.BackendKeyData
		cloned.BackendKeyData = &keyData
	}
	if message.CommandComplete != nil {
		complete := *message.CommandComplete
		cloned.CommandComplete = &complete
	}
	if message.Ready != nil {
		ready := *message.Ready
		cloned.Ready = &ready
	}
	if message.Notification != nil {
		notification := *message.Notification
		cloned.Notification = &notification
	}
	if message.CopyFail != nil {
		copyFail := *message.CopyFail
		cloned.CopyFail = &copyFail
	}
	return &cloned
}
