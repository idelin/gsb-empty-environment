use crate::hash::FxHashMap;

/// Assigns compact IDs to variable-length discrete history patterns.
///
/// Pattern slices are used for lookups, so the hot path does not allocate.
/// Owned patterns are retained only when a genuinely new context appears.
#[derive(Debug)]
pub(crate) struct PatternInterner<T> {
    by_pattern: FxHashMap<Box<[T]>, u32>,
    patterns: Vec<Box<[T]>>,
}

impl<T: Clone + Eq + std::hash::Hash> PatternInterner<T> {
    pub fn new() -> Self {
        Self {
            by_pattern: FxHashMap::default(),
            patterns: Vec::new(),
        }
    }

    pub fn intern(&mut self, pattern: &[T]) -> u32 {
        if let Some(id) = self.by_pattern.get(pattern) {
            return *id;
        }

        let id = u32::try_from(self.patterns.len())
            .expect("more than u32::MAX distinct history patterns");
        let owned: Box<[T]> = pattern.to_vec().into_boxed_slice();
        self.by_pattern.insert(owned.clone(), id);
        self.patterns.push(owned);
        id
    }

    #[must_use]
    pub fn pattern(&self, id: u32) -> &[T] {
        &self.patterns[id as usize]
    }

    #[must_use]
    pub fn len(&self) -> usize {
        self.patterns.len()
    }
}

impl<T: Clone + Eq + std::hash::Hash> Default for PatternInterner<T> {
    fn default() -> Self {
        Self::new()
    }
}
