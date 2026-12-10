use crate::error::InvalidSampleKind;

/// Severity of a structured diagnostic.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Severity {
    /// Informational event, such as a zero-weight sample being ignored.
    Info,
    /// Degraded but mathematically defined event, such as a zero ratio.
    Warning,
    /// Rejected or invalid input.
    Error,
}

/// Stable classification of an aggregate diagnostic.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum DiagnosticKind {
    /// A zero-valued ratio was propagated and forces G/H to zero.
    ZeroValue = 0,
    /// A zero weight was ignored.
    ZeroWeight = 1,
    /// An invalid sample was rejected.
    InvalidSample = 2,
    /// The ordering projection corrected floating-point rounding.
    OrderingCorrection = 3,
}

impl DiagnosticKind {
    /// Number of counters maintained for every kind.
    pub const COUNT: usize = 4;

    /// Stable machine-readable code.
    pub fn code(self) -> &'static str {
        match self {
            Self::ZeroValue => "zero_value",
            Self::ZeroWeight => "zero_weight",
            Self::InvalidSample => "invalid_sample",
            Self::OrderingCorrection => "ordering_correction",
        }
    }
}

/// One structured anomaly record.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Diagnostic {
    /// Local observation index in the source shard/stream.
    pub index: u64,
    /// Machine-readable anomaly class.
    pub kind: DiagnosticKind,
    /// Diagnostic severity.
    pub severity: Severity,
    /// Observed sample value, when available.
    pub value: f64,
    /// Observed sample weight, when available.
    pub weight: f64,
    /// Stable code duplicated from [`DiagnosticKind::code`].
    pub code: &'static str,
    /// Human-readable, statically allocated explanation.
    pub message: &'static str,
}

impl Diagnostic {
    pub(crate) fn zero_value(index: u64, value: f64, weight: f64) -> Self {
        Self {
            index,
            kind: DiagnosticKind::ZeroValue,
            severity: Severity::Warning,
            value,
            weight,
            code: DiagnosticKind::ZeroValue.code(),
            message: "zero ratio makes weighted geometric and harmonic means zero",
        }
    }

    pub(crate) fn zero_weight(index: u64, value: f64, weight: f64) -> Self {
        Self {
            index,
            kind: DiagnosticKind::ZeroWeight,
            severity: Severity::Info,
            value,
            weight,
            code: DiagnosticKind::ZeroWeight.code(),
            message: "zero weight contributes nothing and was ignored",
        }
    }

    pub(crate) fn invalid(
        index: u64,
        kind: InvalidSampleKind,
        value: f64,
        weight: f64,
    ) -> Self {
        Self {
            index,
            kind: DiagnosticKind::InvalidSample,
            severity: Severity::Error,
            value,
            weight,
            code: kind.code(),
            message: kind.message(),
        }
    }
}

/// Fixed-capacity diagnostic log with aggregate counters.
///
/// The ring stores only the most recent [`RECENT_CAPACITY`] records. Counters
/// remain bounded in size and prevent pathological memory growth on streams
/// containing millions of invalid samples.
#[derive(Debug, Clone)]
pub struct Diagnostics {
    total_events: u64,
    counts: [u64; DiagnosticKind::COUNT],
    recent: [Option<Diagnostic>; RECENT_CAPACITY],
    head: usize,
    len: usize,
}

/// Maximum number of recent diagnostic records retained per accumulator.
pub const RECENT_CAPACITY: usize = 16;

impl Default for Diagnostics {
    fn default() -> Self {
        Self {
            total_events: 0,
            counts: [0; DiagnosticKind::COUNT],
            recent: [None; RECENT_CAPACITY],
            head: 0,
            len: 0,
        }
    }
}

impl Diagnostics {
    pub(crate) fn record(&mut self, diagnostic: Diagnostic) {
        self.total_events = self.total_events.saturating_add(1);
        self.counts[diagnostic.kind as usize] =
            self.counts[diagnostic.kind as usize].saturating_add(1);
        self.push_ring(diagnostic);
    }

    fn push_ring(&mut self, diagnostic: Diagnostic) {
        self.recent[self.head] = Some(diagnostic);
        self.head = (self.head + 1) % RECENT_CAPACITY;
        if self.len < RECENT_CAPACITY {
            self.len += 1;
        }
    }

    /// Total number of diagnostic events, including events older than the ring.
    pub fn total_events(&self) -> u64 {
        self.total_events
    }

    /// Number of events of the requested kind.
    pub fn count(&self, kind: DiagnosticKind) -> u64 {
        self.counts[kind as usize]
    }

    /// The newest retained diagnostic, if any.
    pub fn latest(&self) -> Option<Diagnostic> {
        if self.len == 0 {
            return None;
        }
        let latest_index = (self.head + RECENT_CAPACITY - 1) % RECENT_CAPACITY;
        self.recent[latest_index]
    }

    /// Iterate retained diagnostics from oldest to newest.
    pub fn recent(&self) -> RecentDiagnostics<'_> {
        RecentDiagnostics {
            diagnostics: self,
            position: 0,
            remaining: self.len,
        }
    }

    pub(crate) fn merge(&mut self, other: &Diagnostics) {
        self.total_events = self.total_events.saturating_add(other.total_events);
        for index in 0..DiagnosticKind::COUNT {
            self.counts[index] = self.counts[index].saturating_add(other.counts[index]);
        }
        for diagnostic in other.recent() {
            self.push_ring(diagnostic);
        }
    }
}

/// Chronological iterator over the fixed diagnostic ring.
#[derive(Debug)]
pub struct RecentDiagnostics<'a> {
    diagnostics: &'a Diagnostics,
    position: usize,
    remaining: usize,
}

impl<'a> Iterator for RecentDiagnostics<'a> {
    type Item = Diagnostic;

    fn next(&mut self) -> Option<Diagnostic> {
        if self.remaining == 0 {
            return None;
        }
        let oldest =
            (self.diagnostics.head + RECENT_CAPACITY - self.diagnostics.len) % RECENT_CAPACITY;
        let index = (oldest + self.position) % RECENT_CAPACITY;
        self.position += 1;
        self.remaining -= 1;
        self.diagnostics.recent[index]
    }
}
