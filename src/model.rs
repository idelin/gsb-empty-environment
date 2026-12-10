use std::fmt;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    Strict,
    StreamingCompatible,
}

#[derive(Clone, Debug)]
pub struct Config {
    pub mode: Mode,
    pub max_depth: usize,
    pub payload_block_size: usize,
    pub allow_indefinite: bool,
    pub reject_duplicate_keys: bool,
    pub canonical_integers: bool,
    pub canonical_floats: bool,
    pub allow_concatenated: bool,
}

impl Default for Config {
    fn default() -> Self {
        Self::strict()
    }
}

impl Config {
    pub const DEFAULT_MAX_DEPTH: usize = 1024;
    pub const DEFAULT_PAYLOAD_BLOCK_SIZE: usize = 16 * 1024;

    pub fn strict() -> Self {
        Self {
            mode: Mode::Strict,
            max_depth: Self::DEFAULT_MAX_DEPTH,
            payload_block_size: Self::DEFAULT_PAYLOAD_BLOCK_SIZE,
            allow_indefinite: false,
            reject_duplicate_keys: true,
            canonical_integers: true,
            canonical_floats: true,
            allow_concatenated: false,
        }
    }

    pub fn streaming_compatible() -> Self {
        Self {
            mode: Mode::StreamingCompatible,
            max_depth: Self::DEFAULT_MAX_DEPTH,
            payload_block_size: Self::DEFAULT_PAYLOAD_BLOCK_SIZE,
            allow_indefinite: true,
            reject_duplicate_keys: false,
            canonical_integers: false,
            canonical_floats: false,
            allow_concatenated: false,
        }
    }

    pub fn with_max_depth(mut self, max_depth: usize) -> Self {
        self.max_depth = max_depth;
        self
    }

    pub fn with_allow_indefinite(mut self, allow_indefinite: bool) -> Self {
        self.allow_indefinite = allow_indefinite;
        self
    }

    pub fn with_payload_block_size(mut self, payload_block_size: usize) -> Self {
        self.payload_block_size = payload_block_size.max(1);
        self
    }

    pub fn with_duplicate_keys(mut self, reject_duplicate_keys: bool) -> Self {
        self.reject_duplicate_keys = reject_duplicate_keys;
        self
    }

    pub fn with_canonical_integers(mut self, canonical_integers: bool) -> Self {
        self.canonical_integers = canonical_integers;
        self
    }

    pub fn with_canonical_floats(mut self, canonical_floats: bool) -> Self {
        self.canonical_floats = canonical_floats;
        self
    }

    pub fn allow_concatenated(mut self) -> Self {
        self.allow_concatenated = true;
        self
    }

    pub(crate) fn normalized_block_size(&self) -> usize {
        self.payload_block_size.max(1)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ErrorKind {
    UnexpectedEof,
    ReservedHeader,
    IndefiniteLengthForbidden,
    NonCanonicalInteger,
    NonCanonicalFloat,
    InvalidSimpleValue,
    InvalidBreak,
    BreakInMapValue,
    DepthExceeded,
    ChunkTypeMismatch,
    InvalidUtf8,
    DuplicateMapKey,
    TrailingData,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    pub offset: u64,
    pub kind: ErrorKind,
}

impl Error {
    pub(crate) fn new(offset: u64, kind: ErrorKind) -> Self {
        Self { offset, kind }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "CBOR parse error at byte offset {}: {}", self.offset, self.kind)
    }
}

impl fmt::Display for ErrorKind {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let message = match self {
            ErrorKind::UnexpectedEof => "unexpected end of input",
            ErrorKind::ReservedHeader => "reserved or unsupported CBOR header",
            ErrorKind::IndefiniteLengthForbidden => {
                "indefinite-length encoding is forbidden in strict mode"
            }
            ErrorKind::NonCanonicalInteger => "non-shortest integer encoding",
            ErrorKind::NonCanonicalFloat => "non-shortest floating-point encoding",
            ErrorKind::InvalidSimpleValue => "invalid or reserved simple value",
            ErrorKind::InvalidBreak => "unexpected break code 0xff",
            ErrorKind::BreakInMapValue => "break appears before a map value",
            ErrorKind::DepthExceeded => "container nesting depth limit exceeded",
            ErrorKind::ChunkTypeMismatch => "indefinite string chunk has wrong major type or length form",
            ErrorKind::InvalidUtf8 => "text string is not valid UTF-8",
            ErrorKind::DuplicateMapKey => "duplicate map key",
            ErrorKind::TrailingData => "trailing bytes after complete CBOR document",
        };
        f.write_str(message)
    }
}

impl std::error::Error for Error {}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FloatWidth {
    Half = 2,
    Single = 4,
    Double = 8,
}

#[derive(Clone, Copy, Debug)]
pub struct FloatValue {
    pub width: FloatWidth,
    pub raw_bits: u64,
    pub value: f64,
}

impl PartialEq for FloatValue {
    fn eq(&self, other: &Self) -> bool {
        self.width == other.width && self.raw_bits == other.raw_bits
    }
}

impl Eq for FloatValue {}

#[derive(Clone, Debug, PartialEq)]
pub enum Event {
    Tag(u64),
    Unsigned(u64),
    Negative(u64),
    Bool(bool),
    Null,
    Undefined,
    Simple(u8),
    Float(FloatValue),

    BeginByteString { length: u64 },
    ByteData(Vec<u8>),
    EndByteString,

    BeginText { length: u64 },
    TextData(String),
    EndText,

    BeginIndefiniteByteString,
    BeginByteStringChunk { length: u64 },
    EndByteStringChunk,
    EndIndefiniteByteString,

    BeginIndefiniteText,
    BeginTextChunk { length: u64 },
    EndTextChunk,
    EndIndefiniteText,

    BeginArray { length: u64 },
    BeginIndefiniteArray,
    EndArray,

    BeginMap { length: u64 },
    BeginIndefiniteMap,
    EndMap,
}

pub trait EventSink {
    fn event(&mut self, event: Event);
}

impl<F> EventSink for F
where
    F: FnMut(Event),
{
    fn event(&mut self, event: Event) {
        self(event)
    }
}

#[derive(Clone, Debug, Default)]
pub struct EventCollector {
    pub events: Vec<Event>,
}

impl EventCollector {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn with_capacity(capacity: usize) -> Self {
        Self {
            events: Vec::with_capacity(capacity),
        }
    }

    pub fn into_events(self) -> Vec<Event> {
        self.events
    }
}

impl EventSink for EventCollector {
    fn event(&mut self, event: Event) {
        self.events.push(event);
    }
}
