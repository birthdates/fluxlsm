use crate::error::{FluxError, Result};
use serde::{Deserialize, Serialize};
use std::fs::{self, File, OpenOptions};
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub enum WalOp {
    Put,
    Delete,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WalRecord {
    pub seq: u64,
    pub op: WalOp,
    pub key: String,
    pub value: Option<String>,
    pub timestamp: u64,
    pub origin: String,
    pub crc32: u32,
}

impl WalRecord {
    pub fn new(seq: u64, op: WalOp, key: String, value: Option<String>, timestamp: u64, origin: String) -> Self {
        let crc32 = Self::compute_crc(seq, &op, &key, value.as_deref(), timestamp, &origin);
        Self {
            seq,
            op,
            key,
            value,
            timestamp,
            origin,
            crc32,
        }
    }

    pub fn compute_crc(
        seq: u64,
        op: &WalOp,
        key: &str,
        value: Option<&str>,
        timestamp: u64,
        origin: &str,
    ) -> u32 {
        let mut hasher = crc32fast::Hasher::new();
        hasher.update(&seq.to_le_bytes());
        hasher.update(&[match op {
            WalOp::Put => 1u8,
            WalOp::Delete => 2u8,
        }]);
        hasher.update(key.as_bytes());
        if let Some(v) = value {
            hasher.update(&[1u8]);
            hasher.update(v.as_bytes());
        } else {
            hasher.update(&[0u8]);
        }
        hasher.update(&timestamp.to_le_bytes());
        hasher.update(origin.as_bytes());
        hasher.finalize()
    }

    pub fn verify(&self) -> bool {
        let expected = Self::compute_crc(
            self.seq,
            &self.op,
            &self.key,
            self.value.as_deref(),
            self.timestamp,
            &self.origin,
        );
        expected == self.crc32
    }
}

pub struct WriteAheadLog {
    path: PathBuf,
    file: File,
    bytes_written: u64,
    record_count: u64,
}

impl WriteAheadLog {
    pub fn open(path: impl AsRef<Path>) -> Result<Self> {
        let path = path.as_ref().to_path_buf();
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent)?;
        }
        let file = OpenOptions::new().create(true).append(true).open(&path)?;
        let bytes_written = file.metadata()?.len();
        Ok(Self {
            path,
            file,
            bytes_written,
            record_count: 0,
        })
    }

    pub fn append(&mut self, record: &WalRecord) -> Result<()> {
        let mut line = serde_json::to_vec(record)?;
        line.push(b'\n');
        self.file.write_all(&line)?;
        self.file.flush()?;
        self.bytes_written += line.len() as u64;
        self.record_count += 1;
        Ok(())
    }

    pub fn replay(path: impl AsRef<Path>) -> Result<Vec<WalRecord>> {
        let path = path.as_ref();
        if !path.exists() {
            return Ok(Vec::new());
        }
        let file = File::open(path)?;
        let reader = BufReader::new(file);
        let mut records = Vec::new();
        let mut offset = 0u64;
        for line_res in reader.lines() {
            let line = line_res?;
            let line_len = line.len() as u64 + 1;
            if line.trim().is_empty() {
                offset += line_len;
                continue;
            }
            let rec: WalRecord = serde_json::from_str(&line)?;
            let expected = WalRecord::compute_crc(
                rec.seq,
                &rec.op,
                &rec.key,
                rec.value.as_deref(),
                rec.timestamp,
                &rec.origin,
            );
            if rec.crc32 != expected {
                return Err(FluxError::CorruptWal {
                    offset,
                    expected,
                    actual: rec.crc32,
                });
            }
            records.push(rec);
            offset += line_len;
        }
        Ok(records)
    }

    pub fn truncate(&mut self) -> Result<()> {
        self.file = OpenOptions::new()
            .create(true)
            .write(true)
            .truncate(true)
            .open(&self.path)?;
        self.bytes_written = 0;
        self.record_count = 0;
        Ok(())
    }

    pub fn bytes_written(&self) -> u64 {
        self.bytes_written
    }

    pub fn path(&self) -> &Path {
        &self.path
    }
}
