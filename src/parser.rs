use std::collections::HashSet;

use crate::float::{decode_half, is_canonical_float};
use crate::model::{
    Config, Error, ErrorKind, Event, EventSink, FloatValue, FloatWidth,
};
use crate::utf8::Utf8Validator;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum DataKind {
    Byte,
    Text,
}

impl DataKind {
    fn major(self) -> u8 {
        match self {
            DataKind::Byte => 2,
            DataKind::Text => 3,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Role {
    Root,
    Element,
    MapKey(usize),
    MapValue(usize),
    Chunk,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum MapPhase {
    Key,
    Value,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum FrameKind {
    Array,
    Map,
    IndefArray,
    IndefMap,
    IndefBytes,
    IndefText,
}

struct KeyTracker {
    keys: HashSet<Vec<u8>>,
}

impl KeyTracker {
    fn new() -> Self {
        Self {
            keys: HashSet::new(),
        }
    }

    fn insert(&mut self, key: Vec<u8>) -> bool {
        self.keys.insert(key)
    }
}

struct Frame {
    id: usize,
    kind: FrameKind,
    length: Option<u64>,
    seen: u64,
    phase: MapPhase,
    role: Role,
    keys: Option<KeyTracker>,
}

impl Frame {
    fn new(
        id: usize,
        kind: FrameKind,
        length: Option<u64>,
        role: Role,
        keys: Option<KeyTracker>,
    ) -> Self {
        Self {
            id,
            kind,
            length,
            seen: 0,
            phase: MapPhase::Key,
            role,
            keys,
        }
    }
}

struct KeyCapture {
    map_id: usize,
    bytes: Vec<u8>,
    start: u64,
}

struct HeaderState {
    start: u64,
    major: u8,
    ai: u8,
    argument_bytes: [u8; 8],
    argument_len: u8,
    needed: u8,
    role: Role,
}

impl HeaderState {
    fn new(first: u8, start: u64, role: Role) -> Self {
        let major = first >> 5;
        let ai = first & 0x1F;
        let needed = match ai {
            24 => 1,
            25 => 2,
            26 => 4,
            27 => 8,
            _ => 0,
        };
        Self {
            start,
            major,
            ai,
            argument_bytes: [0; 8],
            argument_len: 0,
            needed,
            role,
        }
    }

    fn push_argument_byte(&mut self, byte: u8) {
        let index = usize::from(self.argument_len);
        self.argument_bytes[index] = byte;
        self.argument_len += 1;
    }

    fn argument(&self) -> u64 {
        match self.ai {
            0..=23 => u64::from(self.ai),
            24 => u64::from(self.argument_bytes[0]),
            25 => u64::from(u16::from_be_bytes([
                self.argument_bytes[0],
                self.argument_bytes[1],
            ])),
            26 => u64::from(u32::from_be_bytes([
                self.argument_bytes[0],
                self.argument_bytes[1],
                self.argument_bytes[2],
                self.argument_bytes[3],
            ])),
            27 => u64::from(u64::from_be_bytes(self.argument_bytes)),
            _ => 0,
        }
    }
}

struct PayloadState {
    kind: DataKind,
    remaining: u64,
    role: Role,
    utf8: Utf8Validator,
}

impl PayloadState {
    fn new(kind: DataKind, remaining: u64, role: Role) -> Self {
        Self {
            kind,
            remaining,
            role,
            utf8: Utf8Validator::default(),
        }
    }
}

pub struct Parser {
    config: Config,
    stack: Vec<Frame>,
    key_captures: Vec<KeyCapture>,
    core: Core,
    payload_block: Vec<u8>,
    offset: u64,
    documents: u64,
    root_complete: bool,
    failed: Option<Error>,
    pending_role: Option<Role>,
}

impl Parser {
    pub fn new(config: Config) -> Self {
        Self {
            config,
            stack: Vec::new(),
            key_captures: Vec::new(),
            core: Core::Idle,
            payload_block: Vec::new(),
            offset: 0,
            documents: 0,
            root_complete: false,
            failed: None,
            pending_role: None,
        }
    }

    pub fn strict() -> Self {
        Self::new(Config::strict())
    }

    pub fn streaming_compatible() -> Self {
        Self::new(Config::streaming_compatible())
    }

    pub fn config(&self) -> &Config {
        &self.config
    }

    pub fn stream_offset(&self) -> u64 {
        self.offset
    }

    pub fn documents_completed(&self) -> u64 {
        self.documents
    }

    pub fn reset(&mut self) {
        self.stack.clear();
        self.key_captures.clear();
        self.core = Core::Idle;
        self.payload_block.clear();
        self.offset = 0;
        self.documents = 0;
        self.root_complete = false;
        self.failed = None;
        self.pending_role = None;
    }

    pub fn feed<S>(&mut self, input: &[u8], sink: &mut S) -> Result<(), Error>
    where
        S: EventSink,
    {
        if let Some(error) = &self.failed {
            return Err(error.clone());
        }

        let base_offset = self.offset;
        let mut position = 0usize;

        while position < input.len() {
            let current = std::mem::replace(&mut self.core, Core::Idle);
            let next = match current {
                Core::Idle => {
                    self.handle_idle(input, &mut position, sink, base_offset)
                }
                Core::Header(header) => {
                    self.handle_header(header, input, &mut position, sink, base_offset)
                }
                Core::Payload(payload) => {
                    self.handle_payload(payload, input, &mut position, sink, base_offset)
                }
            };

            match next {
                Ok(core) => self.core = core,
                Err(error) => {
                    self.failed = Some(error.clone());
                    return Err(error);
                }
            }
        }

        self.offset = self.offset.saturating_add(input.len() as u64);
        Ok(())
    }

    pub fn finish(&mut self) -> Result<(), Error> {
        if let Some(error) = &self.failed {
            return Err(error.clone());
        }
        if !matches!(self.core, Core::Idle) || !self.stack.is_empty() {
            return Err(Error::new(self.offset, ErrorKind::UnexpectedEof));
        }
        if self.documents == 0 {
            return Err(Error::new(0, ErrorKind::UnexpectedEof));
        }
        Ok(())
    }

    fn current_role(&self) -> Role {
        match self.stack.last() {
            None => Role::Root,
            Some(frame) => match frame.kind {
                FrameKind::Array | FrameKind::IndefArray => Role::Element,
                FrameKind::Map | FrameKind::IndefMap => match frame.phase {
                    MapPhase::Key => Role::MapKey(frame.id),
                    MapPhase::Value => Role::MapValue(frame.id),
                },
                FrameKind::IndefBytes | FrameKind::IndefText => Role::Chunk,
            },
        }
    }

    fn capture_byte(&mut self, byte: u8) {
        for capture in &mut self.key_captures {
            capture.bytes.push(byte);
        }
    }

    fn capture_slice(&mut self, bytes: &[u8]) {
        for capture in &mut self.key_captures {
            capture.bytes.extend_from_slice(bytes);
        }
    }

    fn handle_idle<S>(
        &mut self,
        input: &[u8],
        position: &mut usize,
        sink: &mut S,
        base_offset: u64,
    ) -> Result<Core, Error>
    where
        S: EventSink,
    {
        let offset = base_offset + *position as u64;
        let first = input[*position];

        if self.root_complete && !self.config.allow_concatenated {
            return Err(Error::new(offset, ErrorKind::TrailingData));
        }

        *position += 1;

        if first == 0xFF {
            self.capture_byte(first);
            self.handle_break(offset, sink)?;
            return Ok(Core::Idle);
        }

        if self.root_complete && self.config.allow_concatenated {
            self.root_complete = false;
        }

        let inherited_role = self.pending_role.take();
        let role = inherited_role.unwrap_or_else(|| self.current_role());
        let is_tag_target = inherited_role.is_some();
        if let Role::MapKey(map_id) = role {
            if self.config.reject_duplicate_keys && !is_tag_target {
                self.key_captures.push(KeyCapture {
                    map_id,
                    bytes: Vec::new(),
                    start: offset,
                });
            }
        }

        self.capture_byte(first);
        let header = HeaderState::new(first, offset, role);
        if header.needed == 0 {
            self.finish_header(header, sink)
        } else {
            Ok(Core::Header(header))
        }
    }

    fn handle_header<S>(
        &mut self,
        mut header: HeaderState,
        input: &[u8],
        position: &mut usize,
        sink: &mut S,
        _base_offset: u64,
    ) -> Result<Core, Error>
    where
        S: EventSink,
    {
        let byte = input[*position];
        *position += 1;

        self.capture_byte(byte);
        header.push_argument_byte(byte);

        if header.argument_len < header.needed {
            return Ok(Core::Header(header));
        }

        self.finish_header(header, sink)
    }

    fn minimal_integer_encoding(ai: u8, argument: &[u8; 8], length: u8) -> bool {
        match ai {
            24 => length == 1 && argument[0] >= 24,
            25 => length == 2 && argument[0] != 0,
            26 => length == 4 && !(argument[0] == 0 && argument[1] == 0),
            27 => length == 8 && argument[..4].iter().any(|&byte| byte != 0),
            _ => true,
        }
    }

    fn ensure_depth(&self, start: u64) -> Result<(), Error> {
        if self.stack.len() >= self.config.max_depth {
            Err(Error::new(start, ErrorKind::DepthExceeded))
        } else {
            Ok(())
        }
    }

    fn finish_header<S>(&mut self, header: HeaderState, sink: &mut S) -> Result<Core, Error>
    where
        S: EventSink,
    {
        if (28..=30).contains(&header.ai) {
            return Err(Error::new(header.start, ErrorKind::ReservedHeader));
        }

        if header.role == Role::Chunk {
            let expected = match self.stack.last().map(|frame| frame.kind) {
                Some(FrameKind::IndefBytes) => Some(DataKind::Byte),
                Some(FrameKind::IndefText) => Some(DataKind::Text),
                _ => None,
            };
            let expected = expected
                .ok_or_else(|| Error::new(header.start, ErrorKind::ChunkTypeMismatch))?;
            if header.ai == 31 || header.major != expected.major() {
                return Err(Error::new(header.start, ErrorKind::ChunkTypeMismatch));
            }
        }

        if header.ai == 31 {
            match header.major {
                2 | 3 | 4 | 5 => {
                    if !self.config.allow_indefinite {
                        return Err(Error::new(
                            header.start,
                            ErrorKind::IndefiniteLengthForbidden,
                        ));
                    }
                    return self.open_indefinite(header, sink);
                }
                _ => return Err(Error::new(header.start, ErrorKind::ReservedHeader)),
            }
        }

        match header.major {
            0 => {
                if self.config.canonical_integers
                    && !Self::minimal_integer_encoding(
                        header.ai,
                        &header.argument_bytes,
                        header.argument_len,
                    )
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalInteger));
                }
                let value = header.argument();
                sink.event(Event::Unsigned(value));
                self.complete_item(header.role, sink)?;
                Ok(Core::Idle)
            }
            1 => {
                if self.config.canonical_integers
                    && !Self::minimal_integer_encoding(
                        header.ai,
                        &header.argument_bytes,
                        header.argument_len,
                    )
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalInteger));
                }
                let magnitude = header.argument();
                sink.event(Event::Negative(magnitude));
                self.complete_item(header.role, sink)?;
                Ok(Core::Idle)
            }
            2 => {
                if self.config.canonical_integers
                    && !Self::minimal_integer_encoding(
                        header.ai,
                        &header.argument_bytes,
                        header.argument_len,
                    )
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalInteger));
                }
                let length = header.argument();
                self.begin_string(DataKind::Byte, length, header.role, sink);
                if length == 0 {
                    self.end_string(DataKind::Byte, header.role, sink)?;
                    self.complete_item(header.role, sink)?;
                    Ok(Core::Idle)
                } else {
                    Ok(Core::Payload(PayloadState::new(
                        DataKind::Byte,
                        length,
                        header.role,
                    )))
                }
            }
            3 => {
                if self.config.canonical_integers
                    && !Self::minimal_integer_encoding(
                        header.ai,
                        &header.argument_bytes,
                        header.argument_len,
                    )
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalInteger));
                }
                let length = header.argument();
                self.begin_string(DataKind::Text, length, header.role, sink);
                if length == 0 {
                    self.end_string(DataKind::Text, header.role, sink)?;
                    self.complete_item(header.role, sink)?;
                    Ok(Core::Idle)
                } else {
                    Ok(Core::Payload(PayloadState::new(
                        DataKind::Text,
                        length,
                        header.role,
                    )))
                }
            }
            4 => {
                if self.config.canonical_integers
                    && !Self::minimal_integer_encoding(
                        header.ai,
                        &header.argument_bytes,
                        header.argument_len,
                    )
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalInteger));
                }
                let length = header.argument();
                self.ensure_depth(header.start)?;
                sink.event(Event::BeginArray { length });
                let id = self.stack.len();
                self.stack.push(Frame::new(
                    id,
                    FrameKind::Array,
                    Some(length),
                    header.role,
                    None,
                ));
                Ok(Core::Idle)
            }
            5 => {
                if self.config.canonical_integers
                    && !Self::minimal_integer_encoding(
                        header.ai,
                        &header.argument_bytes,
                        header.argument_len,
                    )
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalInteger));
                }
                let length = header.argument();
                self.ensure_depth(header.start)?;
                let keys = if self.config.reject_duplicate_keys {
                    Some(KeyTracker::new())
                } else {
                    None
                };
                sink.event(Event::BeginMap { length });
                let id = self.stack.len();
                self.stack.push(Frame::new(
                    id,
                    FrameKind::Map,
                    Some(length),
                    header.role,
                    keys,
                ));
                Ok(Core::Idle)
            }
            6 => {
                if self.config.canonical_integers
                    && !Self::minimal_integer_encoding(
                        header.ai,
                        &header.argument_bytes,
                        header.argument_len,
                    )
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalInteger));
                }
                sink.event(Event::Tag(header.argument()));
                self.pending_role = Some(header.role);
                Ok(Core::Idle)
            }
            7 => self.finish_major_seven(header, sink),
            _ => Err(Error::new(header.start, ErrorKind::ReservedHeader)),
        }
    }

    fn begin_string<S>(
        &self,
        kind: DataKind,
        length: u64,
        role: Role,
        sink: &mut S,
    ) where
        S: EventSink,
    {
        match (kind, role) {
            (DataKind::Byte, Role::Chunk) => {
                sink.event(Event::BeginByteStringChunk { length })
            }
            (DataKind::Text, Role::Chunk) => {
                sink.event(Event::BeginTextChunk { length })
            }
            (DataKind::Byte, _) => sink.event(Event::BeginByteString { length }),
            (DataKind::Text, _) => sink.event(Event::BeginText { length }),
        }
    }

    fn end_string<S>(&self, kind: DataKind, role: Role, sink: &mut S) -> Result<(), Error>
    where
        S: EventSink,
    {
        match (kind, role) {
            (DataKind::Byte, Role::Chunk) => sink.event(Event::EndByteStringChunk),
            (DataKind::Text, Role::Chunk) => sink.event(Event::EndTextChunk),
            (DataKind::Byte, _) => sink.event(Event::EndByteString),
            (DataKind::Text, _) => sink.event(Event::EndText),
        }
        Ok(())
    }

    fn finish_major_seven<S>(
        &mut self,
        header: HeaderState,
        sink: &mut S,
    ) -> Result<Core, Error>
    where
        S: EventSink,
    {
        match header.ai {
            0..=23 => {
                let simple = header.ai;
                let event = match simple {
                    20 => Event::Bool(false),
                    21 => Event::Bool(true),
                    22 => Event::Null,
                    23 => Event::Undefined,
                    other => Event::Simple(other),
                };
                sink.event(event);
                self.complete_item(header.role, sink)?;
                Ok(Core::Idle)
            }
            24 => {
                let value = header.argument_bytes[0];
                if value < 32 {
                    return Err(Error::new(header.start + 1, ErrorKind::InvalidSimpleValue));
                }
                sink.event(Event::Simple(value));
                self.complete_item(header.role, sink)?;
                Ok(Core::Idle)
            }
            25 => {
                let raw_bits = u64::from(u16::from_be_bytes([
                    header.argument_bytes[0],
                    header.argument_bytes[1],
                ]));
                if self.config.canonical_floats
                    && !is_canonical_float(FloatWidth::Half, raw_bits)
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalFloat));
                }
                let value = decode_half(raw_bits as u16);
                sink.event(Event::Float(FloatValue {
                    width: FloatWidth::Half,
                    raw_bits,
                    value,
                }));
                self.complete_item(header.role, sink)?;
                Ok(Core::Idle)
            }
            26 => {
                let raw_bits = u64::from(u32::from_be_bytes([
                    header.argument_bytes[0],
                    header.argument_bytes[1],
                    header.argument_bytes[2],
                    header.argument_bytes[3],
                ]));
                if self.config.canonical_floats
                    && !is_canonical_float(FloatWidth::Single, raw_bits)
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalFloat));
                }
                let value = f32::from_bits(raw_bits as u32) as f64;
                sink.event(Event::Float(FloatValue {
                    width: FloatWidth::Single,
                    raw_bits,
                    value,
                }));
                self.complete_item(header.role, sink)?;
                Ok(Core::Idle)
            }
            27 => {
                let raw_bits = u64::from_be_bytes(header.argument_bytes);
                if self.config.canonical_floats
                    && !is_canonical_float(FloatWidth::Double, raw_bits)
                {
                    return Err(Error::new(header.start, ErrorKind::NonCanonicalFloat));
                }
                let value = f64::from_bits(raw_bits);
                sink.event(Event::Float(FloatValue {
                    width: FloatWidth::Double,
                    raw_bits,
                    value,
                }));
                self.complete_item(header.role, sink)?;
                Ok(Core::Idle)
            }
            _ => Err(Error::new(header.start, ErrorKind::ReservedHeader)),
        }
    }

    fn open_indefinite<S>(&mut self, header: HeaderState, sink: &mut S) -> Result<Core, Error>
    where
        S: EventSink,
    {
        self.ensure_depth(header.start)?;
        let id = self.stack.len();

        match header.major {
            2 => {
                sink.event(Event::BeginIndefiniteByteString);
                self.stack.push(Frame::new(
                    id,
                    FrameKind::IndefBytes,
                    None,
                    header.role,
                    None,
                ));
            }
            3 => {
                sink.event(Event::BeginIndefiniteText);
                self.stack.push(Frame::new(
                    id,
                    FrameKind::IndefText,
                    None,
                    header.role,
                    None,
                ));
            }
            4 => {
                sink.event(Event::BeginIndefiniteArray);
                self.stack.push(Frame::new(
                    id,
                    FrameKind::IndefArray,
                    None,
                    header.role,
                    None,
                ));
            }
            5 => {
                let keys = if self.config.reject_duplicate_keys {
                    Some(KeyTracker::new())
                } else {
                    None
                };
                sink.event(Event::BeginIndefiniteMap);
                self.stack.push(Frame::new(
                    id,
                    FrameKind::IndefMap,
                    None,
                    header.role,
                    keys,
                ));
            }
            _ => return Err(Error::new(header.start, ErrorKind::ReservedHeader)),
        }

        Ok(Core::Idle)
    }

    fn handle_break<S>(&mut self, offset: u64, sink: &mut S) -> Result<(), Error>
    where
        S: EventSink,
    {
        let kind = match self.stack.last().map(|frame| frame.kind) {
            Some(kind) => kind,
            None => return Err(Error::new(offset, ErrorKind::InvalidBreak)),
        };

        match kind {
            FrameKind::IndefArray => {
                sink.event(Event::EndArray);
                let frame = self
                    .stack
                    .pop()
                    .ok_or_else(|| Error::new(offset, ErrorKind::InvalidBreak))?;
                self.complete_item(frame.role, sink)?;
            }
            FrameKind::IndefMap => {
                let phase = self
                    .stack
                    .last()
                    .map(|frame| frame.phase)
                    .ok_or_else(|| Error::new(offset, ErrorKind::InvalidBreak))?;
                if phase != MapPhase::Key {
                    return Err(Error::new(offset, ErrorKind::BreakInMapValue));
                }
                sink.event(Event::EndMap);
                let frame = self
                    .stack
                    .pop()
                    .ok_or_else(|| Error::new(offset, ErrorKind::InvalidBreak))?;
                self.complete_item(frame.role, sink)?;
            }
            FrameKind::IndefBytes => {
                sink.event(Event::EndIndefiniteByteString);
                let frame = self
                    .stack
                    .pop()
                    .ok_or_else(|| Error::new(offset, ErrorKind::InvalidBreak))?;
                self.complete_item(frame.role, sink)?;
            }
            FrameKind::IndefText => {
                sink.event(Event::EndIndefiniteText);
                let frame = self
                    .stack
                    .pop()
                    .ok_or_else(|| Error::new(offset, ErrorKind::InvalidBreak))?;
                self.complete_item(frame.role, sink)?;
            }
            FrameKind::Array | FrameKind::Map => {
                return Err(Error::new(offset, ErrorKind::InvalidBreak));
            }
        }

        Ok(())
    }

    fn complete_item<S>(&mut self, mut role: Role, sink: &mut S) -> Result<(), Error>
    where
        S: EventSink,
    {
        loop {
            match role {
                Role::Root => {
                    self.documents = self.documents.saturating_add(1);
                    self.root_complete = true;
                    return Ok(());
                }
                Role::Element => {
                    let frame = self
                        .stack
                        .last_mut()
                        .ok_or_else(|| Error::new(self.offset, ErrorKind::InvalidBreak))?;
                    frame.seen = frame.seen.saturating_add(1);
                    let closes = frame.kind == FrameKind::Array
                        && frame.length == Some(frame.seen);
                    if !closes {
                        return Ok(());
                    }
                    let frame = self
                        .stack
                        .pop()
                        .ok_or_else(|| Error::new(self.offset, ErrorKind::InvalidBreak))?;
                    sink.event(Event::EndArray);
                    role = frame.role;
                }
                Role::MapKey(map_id) => {
                    if self.config.reject_duplicate_keys {
                        let capture = self.key_captures.pop().ok_or_else(|| {
                            Error::new(self.offset, ErrorKind::DuplicateMapKey)
                        })?;
                        let frame = self.stack.get_mut(capture.map_id).ok_or_else(|| {
                            Error::new(capture.start, ErrorKind::DuplicateMapKey)
                        })?;
                        if let Some(tracker) = frame.keys.as_mut() {
                            if !tracker.insert(capture.bytes) {
                                return Err(Error::new(capture.start, ErrorKind::DuplicateMapKey));
                            }
                        }
                    }
                    let frame = self.stack.get_mut(map_id).ok_or_else(|| {
                        Error::new(self.offset, ErrorKind::DuplicateMapKey)
                    })?;
                    frame.phase = MapPhase::Value;
                    return Ok(());
                }
                Role::MapValue(map_id) => {
                    let frame = self.stack.get_mut(map_id).ok_or_else(|| {
                        Error::new(self.offset, ErrorKind::InvalidBreak)
                    })?;
                    frame.seen = frame.seen.saturating_add(1);
                    frame.phase = MapPhase::Key;
                    let closes = frame.kind == FrameKind::Map
                        && frame.length == Some(frame.seen);
                    if !closes {
                        return Ok(());
                    }
                    let frame = self
                        .stack
                        .pop()
                        .ok_or_else(|| Error::new(self.offset, ErrorKind::InvalidBreak))?;
                    sink.event(Event::EndMap);
                    role = frame.role;
                }
                Role::Chunk => return Ok(()),
            }
        }
    }

    fn handle_payload<S>(
        &mut self,
        mut payload: PayloadState,
        input: &[u8],
        position: &mut usize,
        sink: &mut S,
        base_offset: u64,
    ) -> Result<Core, Error>
    where
        S: EventSink,
    {
        let available = input.len().saturating_sub(*position);
        let wanted = usize::try_from(payload.remaining).unwrap_or(usize::MAX);
        let take = available.min(wanted);
        let data = &input[*position..*position + take];
        let data_offset = base_offset + *position as u64;

        if payload.kind == DataKind::Text {
            payload
                .utf8
                .feed(data, data_offset)
                .map_err(|offset| Error::new(offset, ErrorKind::InvalidUtf8))?;
        }

        self.capture_slice(data);
        self.write_payload_data(payload.kind, data, sink)?;

        *position += take;
        payload.remaining = payload.remaining.saturating_sub(take as u64);

        if payload.remaining > 0 {
            return Ok(Core::Payload(payload));
        }

        if payload.kind == DataKind::Text {
            payload
                .utf8
                .finish()
                .map_err(|offset| Error::new(offset, ErrorKind::InvalidUtf8))?;
        }

        self.flush_payload_block(payload.kind, sink)?;
        self.end_string(payload.kind, payload.role, sink)?;
        self.complete_item(payload.role, sink)?;
        Ok(Core::Idle)
    }

    fn write_payload_data<S>(
        &mut self,
        kind: DataKind,
        mut data: &[u8],
        sink: &mut S,
    ) -> Result<(), Error>
    where
        S: EventSink,
    {
        let block_size = self.config.normalized_block_size();

        while !data.is_empty() {
            if kind == DataKind::Text {
                if let Some(missing) = incomplete_utf8_suffix_len(&self.payload_block) {
                    let take = missing.min(data.len());
                    self.payload_block.extend_from_slice(&data[..take]);
                    data = &data[take..];
                    if take < missing {
                        break;
                    }
                }

                if self.payload_block.len() >= block_size
                    && std::str::from_utf8(&self.payload_block).is_ok()
                {
                    let block = std::mem::take(&mut self.payload_block);
                    let text = String::from_utf8(block)
                        .map_err(|_| Error::new(self.offset, ErrorKind::InvalidUtf8))?;
                    sink.event(Event::TextData(text));
                    continue;
                }
            } else if self.payload_block.len() >= block_size {
                let block = std::mem::take(&mut self.payload_block);
                sink.event(Event::ByteData(block));
                continue;
            }

            let room = block_size.saturating_sub(self.payload_block.len());
            let take = room.min(data.len());
            self.payload_block.extend_from_slice(&data[..take]);
            data = &data[take..];

            if kind == DataKind::Byte && self.payload_block.len() >= block_size {
                let block = std::mem::take(&mut self.payload_block);
                sink.event(Event::ByteData(block));
            }
        }

        if kind == DataKind::Text
            && !self.payload_block.is_empty()
            && self.payload_block.len() >= block_size
            && std::str::from_utf8(&self.payload_block).is_ok()
        {
            let block = std::mem::take(&mut self.payload_block);
            let text = String::from_utf8(block)
                .map_err(|_| Error::new(self.offset, ErrorKind::InvalidUtf8))?;
            sink.event(Event::TextData(text));
        }

        Ok(())
    }

    fn flush_payload_block<S>(&mut self, kind: DataKind, sink: &mut S) -> Result<(), Error>
    where
        S: EventSink,
    {
        if self.payload_block.is_empty() {
            return Ok(());
        }

        match kind {
            DataKind::Byte => {
                let block = std::mem::take(&mut self.payload_block);
                sink.event(Event::ByteData(block));
            }
            DataKind::Text => {
                let block = std::mem::take(&mut self.payload_block);
                let text = String::from_utf8(block)
                    .map_err(|_| Error::new(self.offset, ErrorKind::InvalidUtf8))?;
                sink.event(Event::TextData(text));
            }
        }
        Ok(())
    }
}

fn incomplete_utf8_suffix_len(block: &[u8]) -> Option<usize> {
    match std::str::from_utf8(block) {
        Ok(_) => None,
        Err(error) => match error.error_len() {
            Some(_) => Some(0),
            None => {
                let valid_up_to = error.valid_up_to();
                let suffix = &block[valid_up_to..];
                if suffix.is_empty() {
                    return None;
                }
                let lead = suffix[0];
                let expected = if lead < 0x80 {
                    1
                } else if lead >> 5 == 0b110 {
                    2
                } else if lead >> 4 == 0b1110 {
                    3
                } else if lead >> 3 == 0b11110 {
                    4
                } else {
                    0
                };
                Some(expected.saturating_sub(suffix.len()))
            }
        },
    }
}

pub fn parse_slice(config: Config, bytes: &[u8]) -> Result<Vec<Event>, Error> {
    let mut parser = Parser::new(config);
    let mut collector = EventCollector::new();
    parser.feed(bytes, &mut collector)?;
    parser.finish()?;
    Ok(collector.events)
}

pub fn drive_bytes(config: Config, bytes: &[u8]) -> (Vec<Event>, Option<Error>) {
    let mut parser = Parser::new(config);
    let mut collector = EventCollector::new();
    let mut error = None;
    if let Err(parse_error) = parser.feed(bytes, &mut collector) {
        error = Some(parse_error);
    } else if let Err(finish_error) = parser.finish() {
        error = Some(finish_error);
    }
    (collector.events, error)
}
