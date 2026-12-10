use w11_5091b39462::{
    Config, Error, ErrorKind, Event, EventCollector, Parser,
};

fn hex(input: &str) -> Vec<u8> {
    let digits: String = input.chars().filter(|character| !character.is_whitespace()).collect();
    assert_eq!(digits.len() % 2, 0, "odd hex length: {input}");

    (0..digits.len())
        .step_by(2)
        .map(|index| {
            u8::from_str_radix(&digits[index..index + 2], 16).expect("valid hex byte")
        })
        .collect()
}

fn run_chunks(
    data: &[u8],
    config: &Config,
    chunks: &[Vec<u8>],
) -> (Vec<Event>, Option<Error>) {
    let mut parser = Parser::new(config.clone());
    let mut collector = EventCollector::new();
    let mut error = None;

    for chunk in chunks {
        if let Err(parse_error) = parser.feed(chunk, &mut collector) {
            error = Some(parse_error);
            break;
        }
    }

    if error.is_none() {
        if let Err(finish_error) = parser.finish() {
            error = Some(finish_error);
        }
    }

    (collector.events, error)
}

fn fixed_chunks(data: &[u8], size: usize) -> Vec<Vec<u8>> {
    data.chunks(size).map(<[u8]>::to_vec).collect()
}

struct DeterministicRng(u64);

impl DeterministicRng {
    fn next(&mut self) -> u64 {
        self.0 = self
            .0
            .wrapping_mul(6_364_136_223_846_793_005)
            .wrapping_add(1_442_695_040_888_963_407);
        self.0 >> 33
    }
}

fn random_chunks(data: &[u8], seed: u64) -> Vec<Vec<u8>> {
    let mut rng = DeterministicRng(seed.wrapping_mul(0x9E37_79B9_7F4A_7C15).wrapping_add(1));
    let mut chunks = Vec::new();
    let mut start = 0;

    while start < data.len() {
        let remaining = data.len() - start;
        let max_len = remaining.min(17);
        let length = 1 + (rng.next() % max_len as u64) as usize;
        let end = start + length;
        chunks.push(data[start..end].to_vec());
        start = end;
    }

    chunks
}

fn split_plans(data: &[u8]) -> Vec<Vec<Vec<u8>>> {
    let mut plans = vec![
        data.iter().map(|byte| vec![*byte]).collect::<Vec<_>>(),
        fixed_chunks(data, 2),
        fixed_chunks(data, 3),
        fixed_chunks(data, 5),
        fixed_chunks(data, 7),
        fixed_chunks(data, 16),
        fixed_chunks(data, 64),
    ];

    for seed in 0..8 {
        plans.push(random_chunks(data, seed + 1));
    }

    plans
}

fn assert_chunk_parity(data: &[u8], config: &Config) {
    let whole = run_chunks(data, config, &[data.to_vec()]);

    for plan in split_plans(data) {
        let split = run_chunks(data, config, &plan);
        assert_eq!(
            split.0, whole.0,
            "event mismatch for {} bytes under split plan with {} chunks",
            data.len(),
            plan.len()
        );
        assert_eq!(
            split.1, whole.1,
            "error mismatch for {} bytes under split plan with {} chunks",
            data.len(),
            plan.len()
        );
    }
}

fn head(major: u8, value: u64) -> Vec<u8> {
    if value < 24 {
        vec![(major << 5) | value as u8]
    } else if value <= u8::MAX as u64 {
        let mut encoded = vec![(major << 5) | 24, value as u8];
        encoded
    } else if value <= u16::MAX as u64 {
        let mut encoded = vec![(major << 5) | 25];
        encoded.extend_from_slice(&(value as u16).to_be_bytes());
        encoded
    } else if value <= u32::MAX as u64 {
        let mut encoded = vec![(major << 5) | 26];
        encoded.extend_from_slice(&(value as u32).to_be_bytes());
        encoded
    } else {
        let mut encoded = vec![(major << 5) | 27];
        encoded.extend_from_slice(&value.to_be_bytes());
        encoded
    }
}

fn byte_string(bytes: &[u8]) -> Vec<u8> {
    let mut encoded = head(2, bytes.len() as u64);
    encoded.extend_from_slice(bytes);
    encoded
}

fn text_string(text: &str) -> Vec<u8> {
    let mut encoded = head(3, text.len() as u64);
    encoded.extend_from_slice(text.as_bytes());
    encoded
}

fn corpus() -> Vec<Vec<u8>> {
    let mut cases = vec![
        "00",
        "01",
        "18 17",
        "18 18",
        "19 0100",
        "1a 00010000",
        "1b 0000000100000000",
        "20",
        "38 00",
        "38 01",
        "f4",
        "f5",
        "f6",
        "f7",
        "f8 20",
        "f9 3c00",
        "fa 3f800000",
        "fb 3ff0000000000000",
        "f9 7c00",
        "f9 fc00",
        "f9 7e00",
        "18 00",
        "18 01",
        "19 0018",
        "1a 00000100",
        "1b 0000000000000001",
        "38 00",
        "f8 00",
        "f8 18",
        "f8 1f",
        "fc",
        "fd",
        "fe",
        "1f",
        "3f",
        "df",
        "ff",
        "bf 01 ff",
        "9f ff",
        "bf ff",
        "5f ff",
        "7f ff",
        "9f 01 02 ff",
        "a2 61 61 01 61 61 02",
        "a2 61 61 01 61 61 02",
        "5f 44 aabbccdd 43 eeff99 ff",
        "7f 62 c3a9 63 e29880 ff",
        "5f 40 42 00 ff ff",
        "5f 61 61 ff",
        "7f 41 00 ff",
        "5f 5f ff ff",
        "7f 61 c3",
        "62 61 ff",
        "18",
        "81",
        "9f",
        "5f 44 aa",
        "81 81 81 01",
    ]
    .into_iter()
    .map(hex)
    .collect::<Vec<_>>();

    let mut large_bytes = vec![0xAB; 300];
    cases.push(byte_string(&large_bytes));
    large_bytes.fill(0xCD);
    cases.push(byte_string(&large_bytes));

    let repeated_text = "héllo😀".repeat(20);
    cases.push(text_string(&repeated_text));

    let mut complex = Vec::new();
    complex.extend(head(4, 4));
    complex.extend(head(0, 1));
    complex.extend(text_string("héllo"));
    complex.extend(head(5, 2));
    complex.extend(text_string("a"));
    complex.extend(head(0, 1));
    complex.extend(text_string("b"));
    complex.extend(byte_string(&[0x00, 0xFF, 0x10]));
    complex.extend(head(4, 2));
    complex.extend(head(7, 0x20));
    complex.extend(hex("f5"));
    cases.push(complex);

    cases.push(hex(
        "9f 01 9f 02 03 ff bf 61 61 5f 41 78 ff 61 62 02 ff ff",
    ));
    cases.push(hex("7f 62 c3a9 63 e29880 ff"));

    let prefix_sources = [
        cases[cases.len() - 3].clone(),
        cases[cases.len() - 2].clone(),
        cases[cases.len() - 1].clone(),
    ];
    for source in prefix_sources {
        for length in 0..=source.len() {
            cases.push(source[..length].to_vec());
        }
    }

    cases
}

#[test]
fn all_split_strategies_match_whole_input() {
    let configs = [
        Config::strict().with_payload_block_size(1),
        Config::strict().with_payload_block_size(3),
        Config::strict().with_payload_block_size(16),
        Config::streaming_compatible().with_payload_block_size(1),
        Config::streaming_compatible().with_payload_block_size(3),
        Config::streaming_compatible().with_payload_block_size(16),
    ];

    for config in &configs {
        for data in corpus() {
            assert_chunk_parity(&data, config);
        }
    }
}

#[test]
fn exact_error_offsets_are_stable_under_byte_splitting() {
    let cases: Vec<(Vec<u8>, Config, u64, ErrorKind)> = vec![
        (hex("18 00"), Config::strict(), 0, ErrorKind::NonCanonicalInteger),
        (hex("19 0018"), Config::strict(), 0, ErrorKind::NonCanonicalInteger),
        (hex("38 00"), Config::strict(), 0, ErrorKind::NonCanonicalInteger),
        (hex("fa 3f800000"), Config::strict(), 0, ErrorKind::NonCanonicalFloat),
        (hex("f8 00"), Config::strict(), 1, ErrorKind::InvalidSimpleValue),
        (hex("f8 18"), Config::streaming_compatible(), 1, ErrorKind::InvalidSimpleValue),
        (hex("fc"), Config::strict(), 0, ErrorKind::ReservedHeader),
        (hex("1f"), Config::strict(), 0, ErrorKind::ReservedHeader),
        (hex("3f"), Config::streaming_compatible(), 0, ErrorKind::ReservedHeader),
        (hex("df"), Config::strict(), 0, ErrorKind::ReservedHeader),
        (hex("ff"), Config::strict(), 0, ErrorKind::InvalidBreak),
        (hex("bf 01 ff"), Config::streaming_compatible(), 2, ErrorKind::BreakInMapValue),
        (
            hex("a2 61 61 01 61 61 02"),
            Config::strict(),
            4,
            ErrorKind::DuplicateMapKey,
        ),
        (
            hex("a2 c0 61 61 01 c0 61 61 02"),
            Config::strict(),
            5,
            ErrorKind::DuplicateMapKey,
        ),
        (
            hex("81 81 81 01"),
            Config::strict().with_max_depth(2),
            2,
            ErrorKind::DepthExceeded,
        ),
        (
            hex("5f 61 61 ff"),
            Config::streaming_compatible(),
            1,
            ErrorKind::ChunkTypeMismatch,
        ),
        (
            hex("7f 61 c3"),
            Config::streaming_compatible(),
            2,
            ErrorKind::InvalidUtf8,
        ),
        (hex("18"), Config::strict(), 1, ErrorKind::UnexpectedEof),
        (hex("5f 44 aa"), Config::streaming_compatible(), 3, ErrorKind::UnexpectedEof),
        (hex("9f ff"), Config::strict(), 0, ErrorKind::IndefiniteLengthForbidden),
    ];

    for (data, config, offset, kind) in cases {
        let expected_error = Some(Error::new(offset, kind));
        let whole = run_chunks(&data, &config, &[data.clone()]);
        assert_eq!(whole.1, expected_error, "whole case {data:?}");

        let byte_plan = data.iter().map(|byte| vec![*byte]).collect::<Vec<_>>();
        let byte_split = run_chunks(&data, &config, &byte_plan);
        assert_eq!(byte_split.1, expected_error, "byte case {data:?}");
        assert_eq!(byte_split.0, whole.0);

        for plan in split_plans(&data) {
            let split = run_chunks(&data, &config, &plan);
            assert_eq!(split.1, expected_error, "random/fixed split case {data:?}");
            assert_eq!(split.0, whole.0);
        }
    }
}

#[test]
fn compatible_mode_streams_all_indefinite_string_chunks() {
    let data = hex("5f 44 aabbccdd 43 eeff99 ff");
    let config = Config::streaming_compatible().with_payload_block_size(2);
    let outcome = run_chunks(&data, &config, &[data]);
    assert_eq!(outcome.1, None);

    let expected = vec![
        Event::BeginIndefiniteByteString,
        Event::BeginByteStringChunk { length: 4 },
        Event::ByteData(vec![0xaa, 0xbb]),
        Event::ByteData(vec![0xcc, 0xdd]),
        Event::EndByteStringChunk,
        Event::BeginByteStringChunk { length: 3 },
        Event::ByteData(vec![0xee, 0xff]),
        Event::ByteData(vec![0x99]),
        Event::EndByteStringChunk,
        Event::EndIndefiniteByteString,
    ];
    assert_eq!(outcome.0, expected);

    let byte_plan = data.iter().map(|byte| vec![*byte]).collect::<Vec<_>>();
    let byte_outcome = run_chunks(&data, &config, &byte_plan);
    assert_eq!(byte_outcome.0, expected);
    assert_eq!(byte_outcome.1, None);
}

#[test]
fn compatible_preset_relaxes_canonical_encoding_but_not_well_formedness() {
    let config = Config::streaming_compatible();
    assert_eq!(
        run_chunks(&hex("18 00"), &config, &[hex("18 00")]).1,
        None
    );
    assert_eq!(
        run_chunks(&hex("fa 3f800000"), &config, &[hex("fa 3f800000")]).1,
        None
    );

    let simple = hex("f8 00");
    assert_eq!(
        run_chunks(&simple, &config, &[simple.clone()]).1,
        Some(Error::new(1, ErrorKind::InvalidSimpleValue))
    );
}

#[test]
fn hardened_streaming_allows_indefinite_but_rejects_duplicates() {
    let config = Config::strict().with_allow_indefinite(true);
    let data = hex("bf 61 61 01 61 61 02 ff");
    let outcome = run_chunks(&data, &config, &[data]);
    assert_eq!(
        outcome.1,
        Some(Error::new(4, ErrorKind::DuplicateMapKey))
    );
}

#[test]
fn text_payload_blocks_preserve_utf8_boundaries() {
    let text = "héllo😀";
    let data = text_string(text);
    let config = Config::strict().with_payload_block_size(3);
    let outcome = run_chunks(&data, &config, &[data.clone()]);
    assert_eq!(outcome.1, None);

    let mut decoded = String::new();
    for event in &outcome.0 {
        if let Event::TextData(chunk) = event {
            decoded.push_str(chunk);
        }
    }
    assert_eq!(decoded, text);

    for plan in split_plans(&data) {
        let split = run_chunks(&data, &config, &plan);
        assert_eq!(split.0, outcome.0);
        assert_eq!(split.1, None);
    }
}

#[test]
fn large_payload_streaming_keeps_event_blocks_bounded() {
    let payload = vec![0x5A_u8; 200_000];
    let data = byte_string(&payload);
    let config = Config::strict().with_payload_block_size(4096);
    let whole = run_chunks(&data, &config, &[data.clone()]);
    assert_eq!(whole.1, None);

    let data_events = whole
        .0
        .iter()
        .filter(|event| matches!(event, Event::ByteData(_)))
        .count();
    assert_eq!(data_events, 49);

    let mut concatenated = Vec::new();
    for event in &whole.0 {
        if let Event::ByteData(block) = event {
            concatenated.extend_from_slice(block);
        }
    }
    assert_eq!(concatenated, payload);

    let plans = [
        fixed_chunks(&data, 4097),
        random_chunks(&data, 123),
        data.iter().map(|byte| vec![*byte]).collect::<Vec<_>>(),
    ];
    for plan in &plans {
        let split = run_chunks(&data, &config, plan);
        assert_eq!(split.0, whole.0);
        assert_eq!(split.1, None);
    }
}

#[test]
fn feeding_arbitrary_chunks_through_closure_sink_reaches_eof() {
    let payload = vec![0x11_u8; 5_000_000];
    let data = byte_string(&payload);
    let mut parser = Parser::strict();
    let mut byte_count = 0usize;
    let mut event_count = 0usize;

    for chunk in data.chunks(777) {
        parser
            .feed(chunk, &mut |event| {
                event_count += 1;
                if let Event::ByteData(bytes) = event {
                    byte_count += bytes.len();
                }
            })
            .unwrap();
    }
    parser.finish().unwrap();

    assert_eq!(byte_count, payload.len());
    assert!(event_count > 1);
}
