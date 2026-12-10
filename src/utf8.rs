#[derive(Clone, Debug)]
pub(crate) struct Utf8Validator {
    need: u8,
    first_continuation: bool,
    min_continuation: u8,
    max_continuation: u8,
    lead_offset: u64,
}

impl Default for Utf8Validator {
    fn default() -> Self {
        Self {
            need: 0,
            first_continuation: false,
            min_continuation: 0x80,
            max_continuation: 0xBF,
            lead_offset: 0,
        }
    }
}

impl Utf8Validator {
    pub(crate) fn feed(&mut self, bytes: &[u8], base_offset: u64) -> Result<(), u64> {
        for (index, &byte) in bytes.iter().enumerate() {
            let offset = base_offset + index as u64;
            if self.need == 0 {
                if byte < 0x80 {
                    continue;
                }

                let (need, min_continuation, max_continuation) = match byte {
                    0xC2..=0xDF => (1, 0x80, 0xBF),
                    0xE0 => (2, 0xA0, 0xBF),
                    0xE1..=0xEC => (2, 0x80, 0xBF),
                    0xED => (2, 0x80, 0x9F),
                    0xEE..=0xEF => (2, 0x80, 0xBF),
                    0xF0 => (3, 0x90, 0xBF),
                    0xF1..=0xF3 => (3, 0x80, 0xBF),
                    0xF4 => (3, 0x80, 0x8F),
                    _ => return Err(offset),
                };

                self.need = need;
                self.first_continuation = true;
                self.min_continuation = min_continuation;
                self.max_continuation = max_continuation;
                self.lead_offset = offset;
            } else {
                if !(0x80..=0xBF).contains(&byte) {
                    return Err(offset);
                }
                if self.first_continuation
                    && (byte < self.min_continuation || byte > self.max_continuation)
                {
                    return Err(offset);
                }

                self.first_continuation = false;
                self.need -= 1;
            }
        }
        Ok(())
    }

    pub(crate) fn finish(&self) -> Result<(), u64> {
        if self.need == 0 {
            Ok(())
        } else {
            Err(self.lead_offset)
        }
    }
}
