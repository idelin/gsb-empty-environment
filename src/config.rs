use std::fmt;

/// Logarithmic unit used by [`crate::TransferEntropy::te`].
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Config {
    y_history: usize,
    x_history: usize,
    /// Multiplier converting natural-log transfer entropy to the selected base.
    log_scale: f64,
}

/// Invalid transfer-entropy configuration.
#[derive(Clone, Debug, PartialEq)]
pub enum ConfigError {
    /// The Y (destination) history length must be at least one.
    ZeroYHistory,
    /// The X (source) history length must be at least one.
    ZeroXHistory,
    /// A logarithm base must be finite and strictly positive.
    InvalidLogBase(f64),
}

impl fmt::Display for ConfigError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::ZeroYHistory => write!(f, "Y history length must be at least 1"),
            Self::ZeroXHistory => write!(f, "X history length must be at least 1"),
            Self::InvalidLogBase(base) => {
                write!(f, "log base must be finite and positive, got {base}")
            }
        }
    }
}

impl std::error::Error for ConfigError {}

impl Config {
    /// Creates a natural-log configuration (`nats`).
    pub fn nats(y_history: usize, x_history: usize) -> Result<Self, ConfigError> {
        Self::with_log_base(y_history, x_history, 1.0)
    }

    /// Creates a base-two configuration (`bits`).
    pub fn bits(y_history: usize, x_history: usize) -> Result<Self, ConfigError> {
        Self::with_log_base(y_history, x_history, 2.0)
    }

    /// Creates a configuration using an arbitrary positive logarithm base.
    pub fn with_log_base(
        y_history: usize,
        x_history: usize,
        base: f64,
    ) -> Result<Self, ConfigError> {
        if y_history == 0 {
            return Err(ConfigError::ZeroYHistory);
        }
        if x_history == 0 {
            return Err(ConfigError::ZeroXHistory);
        }
        if !base.is_finite() || base <= 0.0 {
            return Err(ConfigError::InvalidLogBase(base));
        }

        Ok(Self {
            y_history,
            x_history,
            log_scale: 1.0 / base.ln(),
        })
    }

    /// Number of past Y values used as the destination context.
    #[must_use]
    pub const fn y_history(&self) -> usize {
        self.y_history
    }

    /// Number of past X values used as the source context.
    #[must_use]
    pub const fn x_history(&self) -> usize {
        self.x_history
    }

    /// Multiplier from nats to the configured logarithmic unit.
    #[must_use]
    pub const fn log_scale(&self) -> f64 {
        self.log_scale
    }

    pub(crate) fn same_shape(&self, other: &Self) -> bool {
        self.y_history == other.y_history && self.x_history == other.x_history
    }
}

impl Default for Config {
    fn default() -> Self {
        Self::nats(1, 1).expect("the default one-step configuration is valid")
    }
}
