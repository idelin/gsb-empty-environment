use std::collections::HashMap;
use std::hash::{BuildHasherDefault, Hasher};

/// A small, deterministic, allocation-free hasher for the hot count tables.
///
/// Correctness never relies on hash uniqueness: `HashMap` still compares keys
/// with `Eq`. The hasher only avoids the overhead of a randomized SipHash on
/// integer and short-history keys.
#[derive(Clone, Default)]
pub(crate) struct FxHasher {
    state: u64,
}

const FX_MULTIPLIER: u64 = 0x517c_c1b7_2722_0a95;

impl FxHasher {
    #[inline]
    fn mix(&mut self, value: u64) {
        self.state = self.state.rotate_left(5).bitxor(value).wrapping_mul(FX_MULTIPLIER);
    }
}

impl Hasher for FxHasher {
    #[inline]
    fn write(&mut self, bytes: &[u8]) {
        let mut chunks = bytes.chunks_exact(std::mem::size_of::<u64>());
        for chunk in &mut chunks {
            let mut value = [0_u8; std::mem::size_of::<u64>()];
            value.copy_from_slice(chunk);
            self.mix(u64::from_ne_bytes(value));
        }

        let remainder = chunks.remainder();
        if !remainder.is_empty() {
            let mut value = [0_u8; std::mem::size_of::<u64>()];
            value[..remainder.len()].copy_from_slice(remainder);
            self.mix(u64::from_ne_bytes(value));
        }
    }

    #[inline]
    fn write_u8(&mut self, value: u8) {
        self.mix(u64::from(value));
    }

    #[inline]
    fn write_u16(&mut self, value: u16) {
        self.mix(u64::from(value));
    }

    #[inline]
    fn write_u32(&mut self, value: u32) {
        self.mix(u64::from(value));
    }

    #[inline]
    fn write_u64(&mut self, value: u64) {
        self.mix(value);
    }

    #[inline]
    fn write_usize(&mut self, value: usize) {
        self.mix(value as u64);
    }

    #[inline]
    fn finish(&self) -> u64 {
        self.state
    }
}

pub(crate) type FxBuildHasher = BuildHasherDefault<FxHasher>;
pub(crate) type FxHashMap<K, V> = HashMap<K, V, FxBuildHasher>;
