package pgstream

// Message type bytes used by PostgreSQL version 3 wire protocol.
const (
	MsgParse                    byte = 'P' // client: Parse
	MsgBind                     byte = 'B' // client: Bind
	MsgDescribe                 byte = 'D' // client: Describe (same byte as server DataRow)
	MsgExecute                  byte = 'E' // client: Execute (same byte as server ErrorResponse)
	MsgSync                     byte = 'S' // client: Sync (same byte as server ParameterStatus)
	MsgFlush                    byte = 'H' // client: Flush (same byte as server CopyOutResponse)
	MsgTerminate                byte = 'X' // client: Terminate
	MsgQuery                    byte = 'Q' // client: simple Query
	MsgFunctionCall             byte = 'F' // client: FunctionCall
	MsgPassword                 byte = 'p' // client: PasswordMessage
	MsgRowDescription           byte = 'T' // server: RowDescription
	MsgDataRow                  byte = 'D' // server: DataRow
	MsgCommandComplete          byte = 'C' // server: CommandComplete
	MsgReadyForQuery            byte = 'Z' // server: ReadyForQuery
	MsgErrorResponse            byte = 'E' // server: ErrorResponse
	MsgNoticeResponse           byte = 'N' // server: NoticeResponse
	MsgParameterStatus          byte = 'S' // server: ParameterStatus
	MsgBackendKeyData           byte = 'K' // server: BackendKeyData
	MsgAuthentication           byte = 'R' // server: AuthenticationRequest
	MsgNotification             byte = 'A' // server: NotificationResponse
	MsgCopyInResponse           byte = 'G' // server: CopyInResponse
	MsgCopyOutResponse          byte = 'H' // server: CopyOutResponse
	MsgCopyBothResponse         byte = 'W' // server: CopyBothResponse
	MsgCopyData                 byte = 'd' // bidirectional: CopyData
	MsgCopyDone                 byte = 'c' // bidirectional: CopyDone
	MsgCopyFail                 byte = 'f' // bidirectional: CopyFail
	MsgParseComplete            byte = '1' // server: ParseComplete
	MsgBindComplete             byte = '2' // server: BindComplete
	MsgCloseComplete            byte = '3' // server: CloseComplete
	MsgParameterDescription     byte = 't' // server: ParameterDescription
	MsgNoData                   byte = 'n' // server: NoData
	MsgEmptyQueryResponse       byte = 'I' // server: EmptyQueryResponse
	MsgPortalSuspended          byte = 's' // server: PortalSuspended
	MsgFunctionCallResponse     byte = 'V' // server: FunctionCallResponse
	MsgNegotiateProtocolVersion byte = 'v' // server: NegotiateProtocolVersion
)

// Typeless initial packet codes.
const (
	ProtocolVersion30 uint32 = 196608 // 3.0 encoded as major<<16 | minor
	SSLRequestCode    uint32 = 80877103
	CancelRequestCode uint32 = 80877102
	GSSENCRequestCode uint32 = 80877104
)

// Direction identifies which side produced a unidirectional byte stream.
type Direction uint8

const (
	// DirectionAuto infers direction from the initial packet and unambiguous
	// standard message types. Ambiguous D/E/S/H frames are classified by shape.
	DirectionAuto Direction = iota
	// DirectionClient parses frontend -> backend bytes.
	DirectionClient
	// DirectionServer parses backend -> frontend bytes.
	DirectionServer
)

func (d Direction) String() string {
	switch d {
	case DirectionClient:
		return "client"
	case DirectionServer:
		return "server"
	default:
		return "auto"
	}
}

// CopyMode is the copy direction announced by a copy response or requested
// by a COPY query.
type CopyMode uint8

const (
	CopyModeNone CopyMode = iota
	CopyModeIn
	CopyModeOut
	CopyModeBoth
)

func (m CopyMode) String() string {
	switch m {
	case CopyModeIn:
		return "in"
	case CopyModeOut:
		return "out"
	case CopyModeBoth:
		return "both"
	default:
		return "none"
	}
}

// CopyState is the small explicit state machine for the copy subprotocol.
type CopyState uint8

const (
	CopyIdle CopyState = iota
	CopyRequested
	CopyActive
	CopyDone
	CopyFailed
)

func (s CopyState) String() string {
	switch s {
	case CopyRequested:
		return "requested"
	case CopyActive:
		return "active"
	case CopyDone:
		return "done"
	case CopyFailed:
		return "failed"
	default:
		return "idle"
	}
}
