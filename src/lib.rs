//! Streaming, dependency-free RFC 8949 CBOR validation state machine.
//!
//! The parser never builds a document tree. Header state is bounded to nine
//! bytes, string payloads are delivered in deterministic blocks, and the
//! container stack is bounded by [`Config::max_depth`].
//!
//! ```
//! use w11_5091b39462::{EventCollector, Parser};
//!
//! let bytes = [0x82, 0x01, 0x02];
//! let mut parser = Parser::strict();
//! let mut events = EventCollector::new();
//! parser.feed(&bytes, &mut events).unwrap();
//! parser.finish().unwrap();
//! assert_eq!(events.events.len(), 4);
//! ```

#![forbid(unsafe_code)]

mod float;
mod model;
mod parser;
mod utf8;

pub use model::{
    Config, Error, ErrorKind, Event, EventCollector, EventSink, FloatValue, FloatWidth, Mode,
};
pub use parser::{drive_bytes, parse_slice, Parser};

#[cfg(test)]
mod unit_tests {
    use super::*;

    #[test]
    fn strict_rejects_indefinite_and_compatible_accepts() {
        let data = [0x9f, 0x01, 0xff];
        let strict = drive_bytes(Config::strict(), &data);
        assert_eq!(
            strict.1,
            Some(Error::new(0, ErrorKind::IndefiniteLengthForbidden))
        );

        let compatible = drive_bytes(Config::streaming_compatible(), &data);
        assert_eq!(compatible.1, None);
        assert_eq!(
            compatible.0,
            vec![
                Event::BeginIndefiniteArray,
                Event::Unsigned(1),
                Event::EndArray,
            ]
        );
    }

    #[test]
    fn duplicate_key_offset_is_start_of_second_key() {
        let data = [
            0xa2, // map(2)
            0x61, 0x61, // "a"
            0x01,
            0x61, 0x61, // duplicate "a"
            0x02,
        ];
        let outcome = drive_bytes(Config::strict(), &data);
        assert_eq!(
            outcome.1,
            Some(Error::new(4, ErrorKind::DuplicateMapKey))
        );
    }
}
