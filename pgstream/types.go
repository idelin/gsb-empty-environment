package pgstream

// EventKind identifies the logical record delivered to an EventHandler.
type EventKind uint8

const (
	// EventInitial is delivered for the typeless startup/negotiation/cancel packet.
	EventInitial EventKind = iota + 1
	// EventMessage is delivered for a standard typed protocol message.
	EventMessage
	// EventRow is delivered for a complete DataRow and its field events.
	EventRow
)

// EventHandler receives parsed events. Every byte slice and string in an
// event is valid for the duration of Handle. String fields are independent
// copies; byte slices may alias parser buffers or pooled column storage.
// Copy an event with CloneEvent (or use Collector) when it must outlive the
// callback.
type EventHandler func(Event) error

// Event is one independent protocol record. Offsets are always relative to
// the first byte fed to the Parser.
type Event struct {
	Kind      EventKind
	Offset    int64
	Type      byte
	Direction Direction
	Initial   *InitialPacket
	Message   *Message
	Row       Row
}

// Header contains the common standard-message framing metadata.
type Header struct {
	Type          byte
	Offset        int64  // offset of the type byte
	LengthOffset  int64  // offset of the four-byte length field
	PayloadOffset int64  // offset immediately after the length field
	Length        uint32 // length value, including the four length bytes
}

// FrameSize returns type byte plus the declared length field and its body.
func (h Header) FrameSize() uint64 { return uint64(1) + uint64(h.Length) }

// InitialKind classifies the typeless first packet.
type InitialKind uint8

const (
	InitialStartup InitialKind = iota + 1
	InitialSSL
	InitialGSS
	InitialCancel
)

// KeyValue is one startup parameter pair.
type KeyValue struct {
	Key         string
	Value       string
	KeyOffset   int64
	ValueOffset int64
}

// InitialPacket is a StartupMessage, SSL/GSS negotiation request, or CancelRequest.
type InitialPacket struct {
	Kind            InitialKind
	Offset          int64
	LengthOffset    int64
	Length          uint32
	ProtocolVersion uint32
	Code            uint32
	PID             uint32
	SecretKey       uint32
	Parameters      []KeyValue
}

// QueryMessage is the simple Query payload.
type QueryMessage struct {
	Query            string
	QueryOffset      int64
	TerminatorOffset int64
}

// ParseMessage is the extended-protocol Parse message.
type ParseMessage struct {
	Name           string
	NameOffset     int64
	Query          string
	QueryOffset    int64
	ParameterCount int
	ParameterOIDs  []uint32
}

// BindParameter is one Bind parameter value. Length == -1 and Null == true
// represent SQL NULL; Length == 0 and Null == false represent an empty byte
// string or empty text value.
type BindParameter struct {
	Index        int
	Length       int32
	Null         bool
	Value        []byte
	LengthOffset int64
	ValueOffset  int64
}

// BindMessage is the extended-protocol Bind message.
type BindMessage struct {
	PortalName       string
	PortalOffset     int64
	StatementName    string
	StatementOffset  int64
	ParameterFormats []int16
	Parameters       []BindParameter
	ResultFormats    []int16
}

// DescribeMessage is the extended-protocol Describe message.
type DescribeMessage struct {
	ObjectType       byte // 'S' statement or 'P' portal
	ObjectTypeOffset int64
	Name             string
	NameOffset       int64
}

// ExecuteMessage is the extended-protocol Execute message.
type ExecuteMessage struct {
	PortalName    string
	PortalOffset  int64
	MaxRows       uint32
	MaxRowsOffset int64
}

// FunctionCallMessage is the extended-protocol FunctionCall message.
type FunctionCallMessage struct {
	FunctionID         uint32
	FunctionIDOffset   int64
	ArgumentFormats    []int16
	Arguments          []BindParameter
	ResultFormat       int16
	ResultFormatOffset int64
}

// ParameterStatus is a server ParameterStatus message.
type ParameterStatus struct {
	Name        string
	Value       string
	NameOffset  int64
	ValueOffset int64
}

// BackendKeyData is the server PID/secret key pair.
type BackendKeyData struct {
	PID          uint32
	SecretKey    uint32
	PIDOffset    int64
	SecretOffset int64
}

// ColumnDescription describes one RowDescription column.
type ColumnDescription struct {
	Name            string
	NameOffset      int64
	TableOID        uint32
	TableOIDOffset  int64
	Attribute       int16
	AttributeOffset int64
	DataTypeOID     uint32
	DataTypeOffset  int64
	TypeSize        int16
	TypeSizeOffset  int64
	TypeModifier    int32
	TypeModOffset   int64
	Format          int16
	FormatOffset    int64
}

// RowDescription is the structured T message.
type RowDescription struct {
	Columns []ColumnDescription
}

// Column is one DataRow field event.
type Column struct {
	Index        int
	Null         bool
	Length       int32
	Value        []byte
	LengthOffset int64
	ValueOffset  int64
}

// Row is a complete DataRow with independently distinguished fields.
type Row struct {
	Type          byte
	Offset        int64
	LengthOffset  int64
	PayloadOffset int64
	Length        uint32
	ColumnCount   int
	Columns       []Column
}

// CommandComplete is a server CommandComplete message.
type CommandComplete struct {
	CommandTag       string
	TagOffset        int64
	TerminatorOffset int64
}

// ReadyForQuery is the server ready status.
type ReadyForQuery struct {
	Status       byte // 'I', 'T', or 'E'
	StatusOffset int64
}

// ErrorField is one typed field in ErrorResponse or NoticeResponse.
type ErrorField struct {
	Type        byte
	TypeOffset  int64
	Value       string
	ValueOffset int64
}

// ErrorNotice is an E or N message.
type ErrorNotice struct {
	Fields           []ErrorField
	TerminatorOffset int64
}

// NotificationResponse is an A message.
type NotificationResponse struct {
	PID           uint32
	PIDOffset     int64
	Channel       string
	ChannelOffset int64
	Payload       string
	PayloadOffset int64
}

// Authentication is an R message.
type Authentication struct {
	AuthType       uint32
	AuthTypeOffset int64
	Mechanisms     []string
	Data           []byte
}

// ParameterDescription is a server t message.
type ParameterDescription struct {
	ParameterOIDs []uint32
}

// CopyResponse is G, H, or W metadata.
type CopyResponse struct {
	Format        byte // 0 text, 1 binary
	FormatOffset  int64
	ColumnCount   int
	ColumnFormats []int16
}

// CopyDataMessage is one contiguous d block.
type CopyDataMessage struct {
	Data       []byte
	DataOffset int64
}

// CopyFailMessage is an f message containing an error string.
type CopyFailMessage struct {
	Message          string
	MessageOffset    int64
	TerminatorOffset int64
}

// UnknownMessage preserves a message type that this package does not decode
// semantically.
type UnknownMessage struct {
	Payload []byte
}

// Message is the structured representation of one standard typed frame.
// Exactly one semantic pointer is populated for decoded message families.
type Message struct {
	Header

	Query                *QueryMessage
	Parse                *ParseMessage
	Bind                 *BindMessage
	Describe             *DescribeMessage
	Execute              *ExecuteMessage
	FunctionCall         *FunctionCallMessage
	ParameterStatus      *ParameterStatus
	BackendKeyData       *BackendKeyData
	RowDescription       *RowDescription
	CommandComplete      *CommandComplete
	Ready                *ReadyForQuery
	ErrorNotice          *ErrorNotice
	Notification         *NotificationResponse
	Authentication       *Authentication
	ParameterDescription *ParameterDescription
	CopyResponse         *CopyResponse
	CopyData             *CopyDataMessage
	CopyFail             *CopyFailMessage
	Unknown              *UnknownMessage
}
