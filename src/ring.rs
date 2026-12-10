/// A fixed-capacity chronological ring for one discrete series.
#[derive(Clone, Debug)]
pub(crate) struct HistoryRing<T> {
    values: Vec<T>,
    capacity: usize,
    oldest: usize,
    len: usize,
}

impl<T: Copy> HistoryRing<T> {
    pub fn new(capacity: usize) -> Self {
        Self {
            values: Vec::with_capacity(capacity),
            capacity,
            oldest: 0,
            len: 0,
        }
    }

    #[must_use]
    pub const fn len(&self) -> usize {
        self.len
    }

    pub fn push(&mut self, value: T) {
        if self.len < self.capacity {
            self.values.push(value);
            self.len += 1;
        } else {
            self.values[self.oldest] = value;
            self.oldest = (self.oldest + 1) % self.capacity;
        }
    }

    /// Writes the oldest-to-newest last `n` values into `out`.
    pub fn fill_last(&self, n: usize, out: &mut Vec<T>) {
        out.clear();
        if n == 0 || self.len == 0 {
            return;
        }

        let take = n.min(self.len);
        let start = if self.len < self.capacity {
            self.len - take
        } else {
            (self.oldest + self.len - take) % self.capacity
        };

        out.reserve(take);
        for offset in 0..take {
            let index = (start + offset) % self.capacity;
            out.push(self.values[index]);
        }
    }
}
