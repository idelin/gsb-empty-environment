package jmap

type emailChangesArgs struct {
	AccountID  string `json:"accountId"`
	SinceState string `json:"sinceState"`
	MaxChanges int    `json:"maxChanges"`
}

type emailQueryArgs struct {
	AccountID      string `json:"accountId"`
	Filter         any    `json:"filter"`
	Sort           any    `json:"sort"`
	Position       int    `json:"position"`
	Limit          int    `json:"limit"`
	CalculateTotal bool   `json:"calculateTotal"`
}

type emailQueryChangesArgs struct {
	AccountID       string `json:"accountId"`
	SinceQueryState string `json:"sinceQueryState"`
	Filter          any    `json:"filter"`
	Sort            any    `json:"sort"`
	MaxChanges      int    `json:"maxChanges"`
}

type emailSetArgs struct {
	AccountID string                    `json:"accountId"`
	IfInState string                    `json:"ifInState"`
	Create    map[string]map[string]any `json:"create"`
	Update    map[string]map[string]any `json:"update"`
	Destroy   []string                  `json:"destroy"`
}

// SetResponse is the simplified JMAP Email/set response used by the built-in
// synchronization adapter.
type SetResponse struct {
	AccountID string         `json:"accountId"`
	OldState  string         `json:"oldState"`
	NewState  string         `json:"newState"`
	Created   map[string]any `json:"created"`
	Updated   map[string]any `json:"updated"`
	Destroyed []string       `json:"destroyed"`
}

// NewSyncExecutor registers the built-in Email synchronization methods on a
// fresh batch executor. The returned executor is also an http.Handler.
func NewSyncExecutor(engine *Engine) *Executor {
	executor := NewExecutor()
	RegisterEmailMethods(executor, engine)
	return executor
}

// RegisterEmailMethods registers Email/changes, Email/query,
// Email/queryChanges and Email/set on executor.
func RegisterEmailMethods(executor *Executor, engine *Engine) {
	executor.Register("Email/changes", func(ctx *CallContext) (any, error) {
		args, err := decodeCallArgs[emailChangesArgs](ctx)
		if err != nil {
			return nil, err
		}
		return engine.Changes(ChangesRequest{
			AccountID:  args.AccountID,
			Type:       "Email",
			SinceState: args.SinceState,
			MaxChanges: args.MaxChanges,
		})
	})

	executor.Register("Email/query", func(ctx *CallContext) (any, error) {
		args, err := decodeCallArgs[emailQueryArgs](ctx)
		if err != nil {
			return nil, err
		}
		return engine.Query(QueryRequest{
			AccountID:      args.AccountID,
			Type:           "Email",
			Filter:         args.Filter,
			Sort:           args.Sort,
			Position:       args.Position,
			Limit:          args.Limit,
			CalculateTotal: args.CalculateTotal,
		})
	})

	executor.Register("Email/queryChanges", func(ctx *CallContext) (any, error) {
		args, err := decodeCallArgs[emailQueryChangesArgs](ctx)
		if err != nil {
			return nil, err
		}
		return engine.QueryChanges(QueryChangesRequest{
			AccountID:       args.AccountID,
			Type:            "Email",
			SinceQueryState: args.SinceQueryState,
			Filter:          args.Filter,
			Sort:            args.Sort,
			MaxChanges:      args.MaxChanges,
		})
	})

	executor.Register("Email/set", func(ctx *CallContext) (any, error) {
		return handleEmailSet(ctx, engine)
	})
}

func handleEmailSet(ctx *CallContext, engine *Engine) (any, error) {
	args, err := decodeCallArgs[emailSetArgs](ctx)
	if err != nil {
		return nil, err
	}
	if args.AccountID == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "accountId is required")
	}

	oldState := engine.Store.StateOrZero(args.AccountID)
	if args.IfInState != "" && args.IfInState != oldState {
		return nil, NewProtocolError(ErrorStateMismatch,
			"ifInState %s does not match current state %s", args.IfInState, oldState)
	}

	response := &SetResponse{
		AccountID: args.AccountID,
		OldState:  oldState,
		Created:   make(map[string]any),
		Updated:   make(map[string]any),
		Destroyed: []string{},
	}

	for clientID, recordData := range args.Create {
		event, applyErr := engine.Apply(args.AccountID, "Email", OpCreate, "", Record(recordData))
		if applyErr != nil {
			return nil, applyErr
		}
		record, getErr := engine.Store.GetRecord(args.AccountID, "Email", event.ID)
		if getErr != nil {
			return nil, getErr
		}
		response.Created[clientID] = record
	}

	for id, patch := range args.Update {
		if _, applyErr := engine.Apply(args.AccountID, "Email", OpUpdate, id, Record(patch)); applyErr != nil {
			return nil, applyErr
		}
		response.Updated[id] = nil
	}

	for _, id := range args.Destroy {
		if _, applyErr := engine.Apply(args.AccountID, "Email", OpDestroy, id, nil); applyErr != nil {
			return nil, applyErr
		}
		response.Destroyed = append(response.Destroyed, id)
	}

	response.NewState = engine.Store.StateOrZero(args.AccountID)
	return response, nil
}

func decodeCallArgs[T any](ctx *CallContext) (*T, error) {
	var args T
	if err := ctx.DecodeArgs(&args); err != nil {
		return nil, NewProtocolError(ErrorInvalidArguments, "invalid method arguments: %v", err)
	}
	return &args, nil
}
