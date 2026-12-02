package pcepsec

import "fmt"

// ProcessFrame decodes and verifies one complete PCEP frame for a registered
// session.
func (m *Manager) ProcessFrame(sessionID string, frame []byte) (*Message, error) {
	message, err := DecodeFrame(frame)
	if err != nil {
		return nil, err
	}
	if err := m.ProcessMessage(sessionID, message); err != nil {
		return nil, err
	}
	return message, nil
}

// ProcessMessage verifies a decoded PCEP message against the session's
// negotiated capabilities, delegation table, pending SRP IDs, and tenant
// routing exclusions. State changes are committed only after all checks pass.
func (m *Manager) ProcessMessage(sessionID string, message *Message) error {
	if message == nil {
		return newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"nil PCEP message")
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	session, ok := m.sessions[sessionID]
	if !ok {
		return ErrUnknownSession
	}
	if err := m.validatePathLocked(session, message); err != nil {
		return err
	}

	switch message.Type {
	case MsgOpen:
		return m.processOpenLocked(session, message)
	case MsgPCRpt:
		return m.processReportLocked(session, message)
	case MsgPCUpd:
		return m.processUpdateLocked(session, message)
	case MsgPCInitiate:
		return m.processInitiateLocked(session, message)
	default:
		return nil
	}
}

func (m *Manager) processOpenLocked(session *sessionState, message *Message) error {
	if session.opened {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
			message.Type, "duplicate OPEN message on session")
	}
	object, err := singletonObject(message, ClassOpen, TypeDefault, true)
	if err != nil {
		return err
	}
	capabilities, err := ParseOpenCapabilities(object)
	if err != nil {
		return withMessageType(err, message.Type)
	}
	session.opened = true
	session.capabilities = capabilities
	return nil
}

func (m *Manager) processReportLocked(session *sessionState, message *Message) error {
	lspObject, err := singletonObject(message, ClassLSP, TypeDefault, true)
	if err != nil {
		return err
	}
	lsp, err := ParseLSP(lspObject)
	if err != nil {
		return withMessageType(err, message.Type)
	}
	if err := validatePLSPID(lsp.PLSPID, message.Type, false); err != nil {
		return err
	}

	srpObject, hasSRP, err := optionalSingletonObject(message, ClassSRP, TypeDefault)
	if err != nil {
		return err
	}
	var srp *SRPInfo
	if hasSRP {
		srp, err = ParseSRP(srpObject)
		if err != nil {
			return withMessageType(err, message.Type)
		}
	}

	key := lspKey{tenant: session.tenant, pccID: session.pccID, plspID: lsp.PLSPID}
	existing := m.lsps[key]
	if existing != nil && existing.sessionID != session.id {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
			message.Type,
			fmt.Sprintf("cross-session report for PLSP-ID %d owned by session %s",
				lsp.PLSPID, existing.sessionID))
	}

	nameRefValue := nameRef{}
	hasNameRef := false
	if lsp.SymbolicPathName != "" {
		name := nameKey{tenant: session.tenant, pccID: session.pccID, name: lsp.SymbolicPathName}
		nameRefValue, hasNameRef = m.names[name]
		if hasNameRef {
			if nameRefValue.sessionID != session.id {
				return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
					message.Type,
					fmt.Sprintf("symbolic path name %q belongs to another session",
						lsp.SymbolicPathName))
			}
			if nameRefValue.plspID != 0 && nameRefValue.plspID != lsp.PLSPID {
				return newPCEPError(ErrorTypeBadParameterValue, ErrorValueBadParameter,
					message.Type,
					fmt.Sprintf("symbolic path name %q is already bound to PLSP-ID %d",
						lsp.SymbolicPathName, nameRefValue.plspID))
			}
		}
		if existing != nil && existing.symbolicPathName != "" &&
			existing.symbolicPathName != lsp.SymbolicPathName {
			return newPCEPError(ErrorTypeBadParameterValue, ErrorValueBadParameter,
				message.Type,
				fmt.Sprintf("PLSP-ID %d changed symbolic path name from %q to %q",
					lsp.PLSPID, existing.symbolicPathName, lsp.SymbolicPathName))
		}
	}

	if existing == nil {
		initiated := hasNameRef && nameRefValue.pceInitiated
		existing = &lspState{
			tenant:       session.tenant,
			pccID:        session.pccID,
			sessionID:    session.id,
			plspID:       lsp.PLSPID,
			pceInitiated: initiated,
		}
		m.lsps[key] = existing
	}
	existing.delegated = lsp.Delegate
	if lsp.SymbolicPathName != "" {
		existing.symbolicPathName = lsp.SymbolicPathName
		name := nameKey{tenant: session.tenant, pccID: session.pccID, name: lsp.SymbolicPathName}
		m.names[name] = nameRef{
			sessionID:    session.id,
			plspID:       lsp.PLSPID,
			pceInitiated: existing.pceInitiated,
		}
	}

	if srp != nil && srp.ID != 0 {
		delete(session.pendingSRP, srp.ID)
	}
	return nil
}

func (m *Manager) processUpdateLocked(session *sessionState, message *Message) error {
	if !session.opened || !session.capabilities.Update {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueCapabilityNotAdvertised,
			message.Type, "PCUpd received without negotiated stateful update capability")
	}

	srpObject, err := singletonObject(message, ClassSRP, TypeDefault, true)
	if err != nil {
		return err
	}
	srp, err := ParseSRP(srpObject)
	if err != nil {
		return withMessageType(err, message.Type)
	}
	if err := validateRequestSRPID(srp.ID, message.Type); err != nil {
		return err
	}
	if _, pending := session.pendingSRP[srp.ID]; pending {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
			message.Type,
			fmt.Sprintf("SRP-ID %d is already pending and has not been closed", srp.ID))
	}

	lspObject, err := singletonObject(message, ClassLSP, TypeDefault, true)
	if err != nil {
		return err
	}
	lsp, err := ParseLSP(lspObject)
	if err != nil {
		return withMessageType(err, message.Type)
	}
	if err := validatePLSPID(lsp.PLSPID, message.Type, false); err != nil {
		return err
	}

	key := lspKey{tenant: session.tenant, pccID: session.pccID, plspID: lsp.PLSPID}
	lspState, exists := m.lsps[key]
	if !exists {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
			message.Type,
			fmt.Sprintf("PCUpd targets unknown PLSP-ID %d", lsp.PLSPID))
	}
	if lspState.sessionID != session.id {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
			message.Type,
			fmt.Sprintf("PCUpd for PLSP-ID %d crosses session boundary %s -> %s",
				lsp.PLSPID, lspState.sessionID, session.id))
	}
	if !lspState.delegated {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
			message.Type,
			fmt.Sprintf("PCUpd targets PLSP-ID %d which has not been delegated with D=1",
				lsp.PLSPID))
	}
	if lsp.SymbolicPathName != "" && lspState.symbolicPathName != "" &&
		lsp.SymbolicPathName != lspState.symbolicPathName {
		return newPCEPError(ErrorTypeBadParameterValue, ErrorValueBadParameter,
			message.Type,
			fmt.Sprintf("PCUpd symbolic path name %q does not match delegated LSP %q",
				lsp.SymbolicPathName, lspState.symbolicPathName))
	}

	session.pendingSRP[srp.ID] = pendingSRP{
		id:       srp.ID,
		plspID:   lsp.PLSPID,
		kind:     message.Type,
		symbolic: lspState.symbolicPathName,
	}
	return nil
}

func (m *Manager) processInitiateLocked(session *sessionState, message *Message) error {
	if !session.opened || !session.capabilities.Initiate {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueCapabilityNotAdvertised,
			message.Type,
			"PCInitiate received without negotiated stateful initiation capability")
	}

	srpObject, err := singletonObject(message, ClassSRP, TypeDefault, true)
	if err != nil {
		return err
	}
	srp, err := ParseSRP(srpObject)
	if err != nil {
		return withMessageType(err, message.Type)
	}
	if err := validateRequestSRPID(srp.ID, message.Type); err != nil {
		return err
	}
	if _, pending := session.pendingSRP[srp.ID]; pending {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueNonDelegatedLSP,
			message.Type,
			fmt.Sprintf("SRP-ID %d is already pending and has not been closed", srp.ID))
	}

	lspObject, err := singletonObject(message, ClassLSP, TypeDefault, true)
	if err != nil {
		return err
	}
	lsp, err := ParseLSP(lspObject)
	if err != nil {
		return withMessageType(err, message.Type)
	}
	if lsp.PLSPID == 0xfffff {
		return validatePLSPID(lsp.PLSPID, message.Type, false)
	}
	if lsp.SymbolicPathName == "" {
		return newPCEPError(ErrorTypeMandatoryObjectMissing, ErrorValueMissingSymbolicName,
			message.Type, "PCInitiate LSP object is missing SYMBOLIC-PATH-NAME TLV")
	}

	key := lspKey{tenant: session.tenant, pccID: session.pccID, plspID: lsp.PLSPID}
	if lsp.PLSPID != 0 {
		if existing, exists := m.lsps[key]; exists {
			return newPCEPError(ErrorTypeInvalidOperation, ErrorValueInvalidPLSPID,
				message.Type,
				fmt.Sprintf("PCInitiate reuses existing PLSP-ID %d owned by session %s",
					lsp.PLSPID, existing.sessionID))
		}
	}
	name := nameKey{tenant: session.tenant, pccID: session.pccID, name: lsp.SymbolicPathName}
	if existing, exists := m.names[name]; exists {
		return newPCEPError(ErrorTypeBadParameterValue, ErrorValueBadParameter,
			message.Type,
			fmt.Sprintf("PCInitiate symbolic path name %q is already in use by session %s PLSP-ID %d",
				lsp.SymbolicPathName, existing.sessionID, existing.plspID))
	}

	if lsp.PLSPID != 0 {
		m.lsps[key] = &lspState{
			tenant:           session.tenant,
			pccID:            session.pccID,
			sessionID:        session.id,
			plspID:           lsp.PLSPID,
			pceInitiated:     true,
			symbolicPathName: lsp.SymbolicPathName,
		}
	}
	m.names[name] = nameRef{
		sessionID:    session.id,
		plspID:       lsp.PLSPID,
		pceInitiated: true,
	}
	session.pendingSRP[srp.ID] = pendingSRP{
		id:       srp.ID,
		plspID:   lsp.PLSPID,
		kind:     message.Type,
		symbolic: lsp.SymbolicPathName,
	}
	return nil
}

func (m *Manager) validatePathLocked(session *sessionState, message *Message) error {
	eroObjects := activeObjects(message, ClassERO, TypeDefault)
	if len(eroObjects) > 1 {
		return newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, message.Type,
			"message contains more than one ERO object")
	}
	xroObjects := activeObjects(message, ClassXRO, TypeDefault)
	if len(xroObjects) > 1 {
		return newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, message.Type,
			"message contains more than one XRO object")
	}
	if len(eroObjects) == 0 && len(xroObjects) == 0 {
		return nil
	}

	var ero *ERO
	var xro *XRO
	var err error
	if len(eroObjects) == 1 {
		ero, err = ParseERO(eroObjects[0])
		if err != nil {
			return withMessageType(err, message.Type)
		}
	}
	if len(xroObjects) == 1 {
		xro, err = ParseXRO(xroObjects[0])
		if err != nil {
			return withMessageType(err, message.Type)
		}
	}
	policy := m.policies[session.tenant]
	if err := ValidatePath(policy, ero, xro); err != nil {
		return withMessageType(err, message.Type)
	}
	return nil
}

func singletonObject(message *Message, class, objectType uint8, required bool) (Object, error) {
	objects := activeObjects(message, class, objectType)
	if len(objects) > 1 {
		return Object{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject,
			message.Type,
			fmt.Sprintf("message contains duplicate class %d type %d objects", class, objectType))
	}
	if len(objects) == 0 {
		if !required {
			return Object{}, nil
		}
		errorType := ErrorTypeMandatoryObjectMissing
		errorValue := ErrorValueBadObject
		switch class {
		case ClassLSP:
			errorValue = ErrorValueMissingLSP
		case ClassSRP:
			errorValue = ErrorValueMissingSRP
		case ClassERO:
			errorValue = ErrorValueMissingERO
		}
		return Object{}, newPCEPError(errorType, errorValue, message.Type,
			fmt.Sprintf("mandatory class %d type %d object is missing", class, objectType))
	}
	return objects[0], nil
}

func optionalSingletonObject(message *Message, class, objectType uint8) (Object, bool, error) {
	objects := activeObjects(message, class, objectType)
	if len(objects) > 1 {
		return Object{}, false, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject,
			message.Type,
			fmt.Sprintf("message contains duplicate class %d type %d objects", class, objectType))
	}
	if len(objects) == 0 {
		return Object{}, false, nil
	}
	return objects[0], true, nil
}

func activeObjects(message *Message, class, objectType uint8) []Object {
	var result []Object
	for _, object := range message.Objects {
		if object.Ignore {
			continue
		}
		if object.Class == class && object.ObjectType == objectType {
			result = append(result, object)
		}
	}
	return result
}

func validateRequestSRPID(id uint32, messageType MessageType) error {
	if id == 0 {
		return newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, messageType,
			"SRP-ID-number 0 is not allowed in PCUpd or PCInitiate")
	}
	if id == 0xffffffff {
		return newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, messageType,
			"SRP-ID-number 0xFFFFFFFF is reserved")
	}
	return nil
}

func validatePLSPID(id uint32, messageType MessageType, allowZero bool) error {
	if id == 0 && !allowZero {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueInvalidPLSPID, messageType,
			"PLSP-ID 0 is reserved for this PCEP operation")
	}
	if id == 0xfffff {
		return newPCEPError(ErrorTypeInvalidOperation, ErrorValueInvalidPLSPID, messageType,
			"PLSP-ID 0xFFFFF is reserved")
	}
	return nil
}

func withMessageType(err error, messageType MessageType) error {
	pcepErr, ok := AsPCEPError(err)
	if !ok {
		return err
	}
	if pcepErr.MessageType == 0 {
		pcepErr.MessageType = messageType
	}
	return pcepErr
}
