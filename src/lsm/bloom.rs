use serde::{Deserialize, Serialize};

/// Compact double-hashed Bloom filter for skipping SSTables on point lookups.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BloomFilter {
    bits: Vec<u8>,
    bit_count: usize,
    hash_count: u32,
}

impl BloomFilter {
    pub fn with_capacity(expected_items: usize, bits_per_item: usize) -> Self {
        let bit_count = (expected_items.max(16) * bits_per_item.max(8)).max(128);
        let byte_count = bit_count.div_ceil(8);
        let hash_count = ((bits_per_item as f64) * 0.693).round().clamp(2.0, 8.0) as u32;
        Self {
            bits: vec![0u8; byte_count],
            bit_count,
            hash_count,
        }
    }

    pub fn insert(&mut self, key: &[u8]) {
        let (h1, h2) = hashes(key);
        for i in 0..self.hash_count {
            let idx = (h1.wrapping_add((i as u64).wrapping_mul(h2)) as usize) % self.bit_count;
            self.bits[idx / 8] |= 1 << (idx % 8);
        }
    }

    pub fn may_contain(&self, key: &[u8]) -> bool {
        let (h1, h2) = hashes(key);
        for i in 0..self.hash_count {
            let idx = (h1.wrapping_add((i as u64).wrapping_mul(h2)) as usize) % self.bit_count;
            if (self.bits[idx / 8] & (1 << (idx % 8))) == 0 {
                return false;
            }
        }
        true
    }

    pub fn byte_len(&self) -> usize {
        self.bits.len()
    }
}

fn hashes(data: &[u8]) -> (u64, u64) {
    // FNV-1a 64-bit
    let mut h1: u64 = 0xcbf29ce484222325;
    for &b in data {
        h1 ^= b as u64;
        h1 = h1.wrapping_mul(0x100000001b3);
    }
    // DJB2-inspired second hash
    let mut h2: u64 = 5381;
    for &b in data.iter().rev() {
        h2 = h2.wrapping_mul(33).wrapping_add(b as u64);
    }
    if h2 == 0 {
        h2 = 0x9e3779b97f4a7c15;
    }
    (h1, h2)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bloom_filter_roundtrip() {
        let mut bf = BloomFilter::with_capacity(100, 10);
        for i in 0..100 {
            bf.insert(format!("key-{i}").as_bytes());
        }
        for i in 0..100 {
            assert!(bf.may_contain(format!("key-{i}").as_bytes()));
        }
    }
}
