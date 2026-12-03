package jmap

// ChangesRequest is the engine-level request for a standard Foo/changes call.
type ChangesRequest struct {
	AccountID  string `json:"accountId"`
	Type       string `json:"-"`
	SinceState string `json:"sinceState"`
	MaxChanges int    `json:"maxChanges"`
}

// ChangesResponse matches the RFC 8620 Foo/changes response arguments.
type ChangesResponse struct {
	AccountID      string   `json:"accountId"`
	OldState       string   `json:"oldState"`
	NewState       string   `json:"newState"`
	Changed        []string `json:"changed"`
	Created        []string `json:"created"`
	Updated        []string `json:"updated"`
	Destroyed      []string `json:"destroyed"`
	HasMoreChanges bool     `json:"hasMoreChanges"`
}

// Changes returns the ordered event delta after SinceState. If the cursor is
// older than the retained rolling window, it returns cannotCalculateChanges
// instead of omitting events that were truncated.
func (e *Engine) Changes(request ChangesRequest) (*ChangesResponse, error) {
	if request.AccountID == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "accountId is required")
	}
	if request.Type == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "record type is required")
	}

	since, err := DecodeState(request.SinceState)
	if err != nil {
		return nil, NewProtocolError(ErrorInvalidArguments, "%v", err)
	}

	e.Store.mu.RLock()
	defer e.Store.mu.RUnlock()

	account, exists := e.Store.accounts[request.AccountID]
	if !exists {
		return nil, NewProtocolError(ErrorAccountNotFound, "account %q not found", request.AccountID)
	}
	if since > account.version {
		return nil, NewProtocolError(ErrorStateMismatch,
			"sinceState %d is ahead of current state %d", since, account.version)
	}

	// history[0].Seq is the oldest retained event. State history[0].Seq-1
	// is the latest cursor whose following events are all still retained.
	oldestResumableState := uint64(0)
	if len(account.history) > 0 {
		oldestResumableState = account.history[0].Seq - 1
	}
	if since < oldestResumableState {
		return nil, NewProtocolError(ErrorCannotCalculateChanges,
			"sinceState %s predates the retained %s change window; oldest resumable state is %s; "+
				"issue %s/query and perform a full resynchronization",
			EncodeState(since), request.Type, EncodeState(oldestResumableState), request.Type)
	}

	available := make([]ChangeEvent, 0)
	for _, event := range account.history {
		if event.Type == request.Type && event.Seq > since {
			available = append(available, event)
		}
	}

	selected := available
	hasMore := false
	if request.MaxChanges > 0 && len(available) > request.MaxChanges {
		selected = available[:request.MaxChanges]
		hasMore = true
	}

	response := &ChangesResponse{
		AccountID:      request.AccountID,
		OldState:       EncodeState(since),
		NewState:       EncodeState(account.version),
		Changed:        make([]string, 0, len(selected)),
		Created:        []string{},
		Updated:        []string{},
		Destroyed:      []string{},
		HasMoreChanges: hasMore,
	}

	for _, event := range selected {
		response.Changed = append(response.Changed, event.ID)
		switch event.Op {
		case OpCreate:
			response.Created = append(response.Created, event.ID)
		case OpUpdate:
			response.Updated = append(response.Updated, event.ID)
		case OpDestroy:
			response.Destroyed = append(response.Destroyed, event.ID)
		}
	}

	if hasMore {
		response.NewState = EncodeState(selected[len(selected)-1].Seq)
	}

	return response, nil
}
