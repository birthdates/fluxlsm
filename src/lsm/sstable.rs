use crate::error::{FluxError, Result};
use crate::lsm::bloom::BloomFilter;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct VersionedValue {
    pub value: Option<String>, // None = tombstone
    pub timestamp: u64,
    pub seq: u64,
    pub origin: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SstableEntry {
    pub key: String,
    pub val: VersionedValue,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct SstableFile {
    id: u64,
    level: usize,
    min_key: String,
    max_key: String,
    bloom: BloomFilter,
    entries: Vec<SstableEntry>,
    checksum: u32,
}

#[derive(Debug, Clone)]
pub struct SstableMeta {
    pub id: u64,
    pub level: usize,
    pub path: PathBuf,
    pub min_key: String,
    pub max_key: String,
    pub entry_count: usize,
    pub tombstone_count: usize,
    pub size_bytes: u64,
    pub bloom: BloomFilter,
}

impl SstableMeta {
    pub fn write_from_map(
        dir: impl AsRef<Path>,
        id: u64,
        level: usize,
        entries_map: &BTreeMap<String, VersionedValue>,
    ) -> Result<Self> {
        let dir = dir.as_ref();
        fs::create_dir_all(dir)?;
        let path = dir.join(format!("sst_L{level}_{id:06}.sst"));

        let mut bloom = BloomFilter::with_capacity(entries_map.len(), 10);
        let mut entries = Vec::with_capacity(entries_map.len());
        let mut tombstones = 0usize;
        for (k, v) in entries_map {
            bloom.insert(k.as_bytes());
            if v.value.is_none() {
                tombstones += 1;
            }
            entries.push(SstableEntry {
                key: k.clone(),
                val: v.clone(),
            });
        }

        let min_key = entries.first().map(|e| e.key.clone()).unwrap_or_default();
        let max_key = entries.last().map(|e| e.key.clone()).unwrap_or_default();
        let payload = serde_json::to_vec(&entries)?;
        let checksum = crc32fast::hash(&payload);

        let sst = SstableFile {
            id,
            level,
            min_key: min_key.clone(),
            max_key: max_key.clone(),
            bloom: bloom.clone(),
            entries,
            checksum,
        };

        let encoded = serde_json::to_vec(&sst)?;
        let mut file = File::create(&path)?;
        file.write_all(&encoded)?;
        file.flush()?;
        let size_bytes = encoded.len() as u64;

        Ok(Self {
            id,
            level,
            path,
            min_key,
            max_key,
            entry_count: entries_map.len(),
            tombstone_count: tombstones,
            size_bytes,
            bloom,
        })
    }

    pub fn load_meta(path: impl AsRef<Path>) -> Result<Self> {
        let path = path.as_ref().to_path_buf();
        let mut buf = Vec::new();
        File::open(&path)?.read_to_end(&mut buf)?;
        let size_bytes = buf.len() as u64;
        let sst: SstableFile = serde_json::from_slice(&buf)?;
        let payload = serde_json::to_vec(&sst.entries)?;
        let actual = crc32fast::hash(&payload);
        if actual != sst.checksum {
            return Err(FluxError::CorruptSstable {
                path: path.display().to_string(),
                reason: format!("checksum mismatch ({:#010x} != {:#010x})", sst.checksum, actual),
            });
        }
        let tombstone_count = sst.entries.iter().filter(|e| e.val.value.is_none()).count();
        Ok(Self {
            id: sst.id,
            level: sst.level,
            path,
            min_key: sst.min_key,
            max_key: sst.max_key,
            entry_count: sst.entries.len(),
            tombstone_count,
            size_bytes,
            bloom: sst.bloom,
        })
    }

    pub fn read_all(&self) -> Result<Vec<SstableEntry>> {
        let mut buf = Vec::new();
        File::open(&self.path)?.read_to_end(&mut buf)?;
        let sst: SstableFile = serde_json::from_slice(&buf)?;
        Ok(sst.entries)
    }

    pub fn get(&self, key: &str) -> Result<Option<VersionedValue>> {
        if key < self.min_key.as_str() || key > self.max_key.as_str() {
            return Ok(None);
        }
        if !self.bloom.may_contain(key.as_bytes()) {
            return Ok(None);
        }
        let entries = self.read_all()?;
        match entries.binary_search_by(|e| e.key.as_str().cmp(key)) {
            Ok(idx) => Ok(Some(entries[idx].val.clone())),
            Err(_) => Ok(None),
        }
    }
}
