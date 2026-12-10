//! # Streaming transfer entropy
//!
//! A zero-external-dependency Rust library for incremental transfer-entropy
//! estimation between two ordered discrete series.
//!
//! ```
//! use w11_df208c5128::TransferEntropy;
//!
//! let mut te = TransferEntropy::<u64>::new(1, 1).unwrap();
//! for t in 0..10_000 {
//!     let x = (t * 7) % 2;
//!     let y = if t == 0 { 0 } else { ((t - 1) * 7) % 2 };
//!     te.push(x as u64, y as u64);
//! }
//! assert!(te.te_nats() >= 0.0);
//! ```
//!
//! The estimator uses exact integer count tables. Its primary value is the
//! empirical conditional mutual information, so it is nonnegative up to a
//! final floating-point clamp. Independent processes converge to zero as the
//! sample count grows. Contiguous shards retain boundary history and can be
//! merged without losing lag terms.

#![forbid(unsafe_code)]

mod config;
mod estimator;
mod hash;
mod intern;
mod ring;

pub use config::{Config, ConfigError};
pub use estimator::{merge_shards, MergeError, TeReport, TransferEntropy};
