pub mod bloom;
pub mod sstable;
pub mod wal;

use crate::config::CompactionPolicy;
use crate::error::Result;
use sstable::{SstableMeta, VersionedValue};
use std::collections::{BTreeMap, VecDeque};
use std::fs;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};
use wal::{WalOp, WalRecord, WriteAheadLog};

pub const MAX_LEVELS: usize = 4;
const MAX_WAL_HISTORY: usize = 200;
const MAX_EVENTS: usize = 80;

#[derive(Debug, Clone)]
pub struct CompactionEvent {
    pub from_level: usize,
    pub to_level: usize,
    pub inputs: usize,
    pub output_entries: usize,
    pub dropped_tombstones: usize,
    pub policy: String,
    pub timestamp_ms: u64,
}

#[derive(Debug, Clone)]
pub struct UndoEntry {
    pub key: String,
    pub previous: Option<String>,
}

pub struct LsmEngine {
    pub node_id: String,
    pub data_dir: PathBuf,
    pub memtable: BTreeMap<String, VersionedValue>,
    pub memtable_bytes: usize,
    pub memtable_max_bytes: usize,
    pub l0_threshold: usize,
    pub level_multiplier: usize,
    pub policy: CompactionPolicy,
    pub levels: Vec<Vec<SstableMeta>>,
    pub wal: WriteAheadLog,
    pub wal_history: VecDeque<WalRecord>,
    pub next_seq: u64,
    pub next_sst_id: u64,
    pub total_puts: u64,
    pub total_deletes: u64,
    pub total_gets: u64,
    pub bloom_hits: u64,
    pub bloom_skips: u64,
    pub total_flushes: u64,
    pub total_compactions: u64,
    pub compaction_events: VecDeque<CompactionEvent>,
    pub undo_stack: Vec<UndoEntry>,
    pub redo_stack: Vec<(String, Option<String>)>,
}

impl LsmEngine {
    pub fn open(
        node_id: impl Into<String>,
        data_dir: impl AsRef<Path>,
        memtable_max_bytes: usize,
        l0_threshold: usize,
        level_multiplier: usize,
        policy: CompactionPolicy,
    ) -> Result<Self> {
        let node_id = node_id.into();
        let data_dir = data_dir.as_ref().to_path_buf();
        fs::create_dir_all(&data_dir)?;
        let wal_path = data_dir.join("active.wal");
        let sst_dir = data_dir.join("sst");
        fs::create_dir_all(&sst_dir)?;

        let mut levels: Vec<Vec<SstableMeta>> = (0..MAX_LEVELS).map(|_| Vec::new()).collect();
        let mut max_sst_id = 0u64;
        for entry in fs::read_dir(&sst_dir)? {
            let entry = entry?;
            let path = entry.path();
            if path.extension().and_then(|e| e.to_str()) == Some("sst") {
                if let Ok(meta) = SstableMeta::load_meta(&path) {
                    max_sst_id = max_sst_id.max(meta.id);
                    if meta.level < MAX_LEVELS {
                        levels[meta.level].push(meta);
                    }
                }
            }
        }
        for lvl in &mut levels {
            lvl.sort_by_key(|m| m.id);
        }

        let wal = WriteAheadLog::open(&wal_path)?;
        let mut engine = Self {
            node_id,
            data_dir,
            memtable: BTreeMap::new(),
            memtable_bytes: 0,
            memtable_max_bytes: memtable_max_bytes.max(256),
            l0_threshold: l0_threshold.max(2),
            level_multiplier: level_multiplier.max(2),
            policy,
            levels,
            wal,
            wal_history: VecDeque::with_capacity(MAX_WAL_HISTORY),
            next_seq: 1,
            next_sst_id: max_sst_id + 1,
            total_puts: 0,
            total_deletes: 0,
            total_gets: 0,
            bloom_hits: 0,
            bloom_skips: 0,
            total_flushes: 0,
            total_compactions: 0,
            compaction_events: VecDeque::with_capacity(MAX_EVENTS),
            undo_stack: Vec::new(),
            redo_stack: Vec::new(),
        };

        engine.replay_wal()?;
        Ok(engine)
    }

    pub fn replay_wal(&mut self) -> Result<usize> {
        let records = WriteAheadLog::replay(self.wal.path())?;
        let count = records.len();
        self.memtable.clear();
        self.memtable_bytes = 0;
        self.wal_history.clear();
        for rec in records {
            self.next_seq = self.next_seq.max(rec.seq + 1);
            let vv = VersionedValue {
                value: rec.value.clone(),
                timestamp: rec.timestamp,
                seq: rec.seq,
                origin: rec.origin.clone(),
            };
            self.memtable_bytes += rec.key.len() + rec.value.as_ref().map(|v| v.len()).unwrap_or(0);
            self.memtable.insert(rec.key.clone(), vv);
            self.push_wal_history(rec);
        }
        Ok(count)
    }

    pub fn put(&mut self, key: impl Into<String>, value: impl Into<String>) -> Result<WalRecord> {
        let key = key.into();
        let value = value.into();
        let prev = self.get_internal_no_metrics(&key)?;
        self.undo_stack.push(UndoEntry {
            key: key.clone(),
            previous: prev,
        });
        self.redo_stack.clear();
        self.apply_put(key, value, now_ms(), self.node_id.clone(), true)
    }

    pub fn apply_replicated(
        &mut self,
        key: String,
        value: Option<String>,
        timestamp: u64,
        origin: String,
    ) -> Result<bool> {
        if let Some(existing) = self.get_versioned(&key)? {
            // Last-Write-Wins (LWW) with deterministic origin tie-break
            if existing.timestamp > timestamp
                || (existing.timestamp == timestamp && existing.origin >= origin)
            {
                return Ok(false);
            }
        }
        match value {
            Some(v) => {
                self.apply_put(key, v, timestamp, origin, true)?;
            }
            None => {
                self.apply_delete(key, timestamp, origin, true)?;
            }
        }
        Ok(true)
    }

    fn apply_put(
        &mut self,
        key: String,
        value: String,
        timestamp: u64,
        origin: String,
        check_flush: bool,
    ) -> Result<WalRecord> {
        let seq = self.next_seq;
        self.next_seq += 1;
        let rec = WalRecord::new(seq, WalOp::Put, key.clone(), Some(value.clone()), timestamp, origin.clone());
        self.wal.append(&rec)?;
        self.push_wal_history(rec.clone());
        self.memtable_bytes += key.len() + value.len();
        self.memtable.insert(
            key,
            VersionedValue {
                value: Some(value),
                timestamp,
                seq,
                origin,
            },
        );
        self.total_puts += 1;
        if check_flush && self.memtable_bytes >= self.memtable_max_bytes {
            self.flush_memtable()?;
        }
        Ok(rec)
    }

    pub fn delete(&mut self, key: impl Into<String>) -> Result<WalRecord> {
        let key = key.into();
        let prev = self.get_internal_no_metrics(&key)?;
        self.undo_stack.push(UndoEntry {
            key: key.clone(),
            previous: prev,
        });
        self.redo_stack.clear();
        self.apply_delete(key, now_ms(), self.node_id.clone(), true)
    }

    fn apply_delete(
        &mut self,
        key: String,
        timestamp: u64,
        origin: String,
        check_flush: bool,
    ) -> Result<WalRecord> {
        let seq = self.next_seq;
        self.next_seq += 1;
        let rec = WalRecord::new(seq, WalOp::Delete, key.clone(), None, timestamp, origin.clone());
        self.wal.append(&rec)?;
        self.push_wal_history(rec.clone());
        self.memtable_bytes += key.len() + 8;
        self.memtable.insert(
            key,
            VersionedValue {
                value: None,
                timestamp,
                seq,
                origin,
            },
        );
        self.total_deletes += 1;
        if check_flush && self.memtable_bytes >= self.memtable_max_bytes {
            self.flush_memtable()?;
        }
        Ok(rec)
    }

    pub fn undo(&mut self) -> Result<Option<String>> {
        let Some(entry) = self.undo_stack.pop() else {
            return Ok(None);
        };
        let current = self.get_internal_no_metrics(&entry.key)?;
        self.redo_stack.push((entry.key.clone(), current));
        match entry.previous {
            Some(v) => {
                self.apply_put(entry.key.clone(), v, now_ms(), self.node_id.clone(), true)?;
                Ok(Some(format!("undid change to '{}'", entry.key)))
            }
            None => {
                self.apply_delete(entry.key.clone(), now_ms(), self.node_id.clone(), true)?;
                Ok(Some(format!("undid insert of '{}'", entry.key)))
            }
        }
    }

    pub fn redo(&mut self) -> Result<Option<String>> {
        let Some((key, val)) = self.redo_stack.pop() else {
            return Ok(None);
        };
        let current = self.get_internal_no_metrics(&key)?;
        self.undo_stack.push(UndoEntry {
            key: key.clone(),
            previous: current,
        });
        match val {
            Some(v) => {
                self.apply_put(key.clone(), v, now_ms(), self.node_id.clone(), true)?;
                Ok(Some(format!("redid put '{}'", key)))
            }
            None => {
                self.apply_delete(key.clone(), now_ms(), self.node_id.clone(), true)?;
                Ok(Some(format!("redid delete '{}'", key)))
            }
        }
    }

    pub fn get(&mut self, key: &str) -> Result<Option<String>> {
        self.total_gets += 1;
        if let Some(v) = self.memtable.get(key) {
            return Ok(v.value.clone());
        }
        for lvl in &self.levels {
            for meta in lvl.iter().rev() {
                if key < meta.min_key.as_str() || key > meta.max_key.as_str() {
                    continue;
                }
                if !meta.bloom.may_contain(key.as_bytes()) {
                    self.bloom_skips += 1;
                    continue;
                }
                self.bloom_hits += 1;
                if let Some(v) = meta.get(key)? {
                    return Ok(v.value);
                }
            }
        }
        Ok(None)
    }

    fn get_internal_no_metrics(&self, key: &str) -> Result<Option<String>> {
        Ok(self.get_versioned(key)?.and_then(|v| v.value))
    }

    pub fn get_versioned(&self, key: &str) -> Result<Option<VersionedValue>> {
        if let Some(v) = self.memtable.get(key) {
            return Ok(Some(v.clone()));
        }
        for lvl in &self.levels {
            for meta in lvl.iter().rev() {
                if let Some(v) = meta.get(key)? {
                    return Ok(Some(v));
                }
            }
        }
        Ok(None)
    }

    pub fn scan(&self, prefix: &str, limit: usize) -> Result<Vec<(String, String)>> {
        let mut merged: BTreeMap<String, VersionedValue> = BTreeMap::new();
        // Oldest to newest across levels
        for lvl in self.levels.iter().rev() {
            for meta in lvl {
                for entry in meta.read_all()? {
                    if entry.key.starts_with(prefix) {
                        merged.insert(entry.key, entry.val);
                    }
                }
            }
        }
        for (k, v) in &self.memtable {
            if k.starts_with(prefix) {
                merged.insert(k.clone(), v.clone());
            }
        }
        Ok(merged
            .into_iter()
            .filter_map(|(k, v)| v.value.map(|val| (k, val)))
            .take(limit)
            .collect())
    }

    pub fn flush_memtable(&mut self) -> Result<Option<SstableMeta>> {
        if self.memtable.is_empty() {
            return Ok(None);
        }
        let id = self.next_sst_id;
        self.next_sst_id += 1;
        let sst_dir = self.data_dir.join("sst");
        let meta = SstableMeta::write_from_map(&sst_dir, id, 0, &self.memtable)?;
        self.levels[0].push(meta.clone());
        self.memtable.clear();
        self.memtable_bytes = 0;
        self.wal.truncate()?;
        self.total_flushes += 1;

        if self.levels[0].len() >= self.l0_threshold {
            self.compact_level(0)?;
        }
        Ok(Some(meta))
    }

    pub fn compact_all(&mut self) -> Result<usize> {
        let mut count = 0;
        if !self.memtable.is_empty() {
            self.flush_memtable()?;
        }
        for lvl in 0..(MAX_LEVELS - 1) {
            if !self.levels[lvl].is_empty() {
                if self.compact_level(lvl)? {
                    count += 1;
                }
            }
        }
        Ok(count)
    }

    pub fn compact_level(&mut self, level: usize) -> Result<bool> {
        if level + 1 >= MAX_LEVELS || self.levels[level].is_empty() {
            return Ok(false);
        }
        if self.policy == CompactionPolicy::Fifo && level == 0 && self.levels[0].len() > self.l0_threshold {
            let old = self.levels[0].remove(0);
            let _ = fs::remove_file(&old.path);
            self.total_compactions += 1;
            self.push_event(CompactionEvent {
                from_level: 0,
                to_level: 0,
                inputs: 1,
                output_entries: 0,
                dropped_tombstones: old.tombstone_count,
                policy: "fifo".to_string(),
                timestamp_ms: now_ms(),
            });
            return Ok(true);
        }

        let inputs_a = std::mem::take(&mut self.levels[level]);
        let inputs_b = std::mem::take(&mut self.levels[level + 1]);
        let input_count = inputs_a.len() + inputs_b.len();

        let mut merged: BTreeMap<String, VersionedValue> = BTreeMap::new();
        for meta in inputs_b.iter().chain(inputs_a.iter()) {
            for entry in meta.read_all()? {
                match merged.get(&entry.key) {
                    Some(existing) if existing.seq > entry.val.seq => {}
                    _ => {
                        merged.insert(entry.key, entry.val);
                    }
                }
            }
        }

        let mut dropped_tombstones = 0usize;
        if level + 1 == MAX_LEVELS - 1 {
            let before = merged.len();
            merged.retain(|_, v| v.value.is_some());
            dropped_tombstones = before - merged.len();
        }

        for meta in inputs_a.iter().chain(inputs_b.iter()) {
            let _ = fs::remove_file(&meta.path);
        }

        let out_entries = merged.len();
        if !merged.is_empty() {
            let id = self.next_sst_id;
            self.next_sst_id += 1;
            let sst_dir = self.data_dir.join("sst");
            let new_meta = SstableMeta::write_from_map(&sst_dir, id, level + 1, &merged)?;
            self.levels[level + 1].push(new_meta);
        }

        self.total_compactions += 1;
        self.push_event(CompactionEvent {
            from_level: level,
            to_level: level + 1,
            inputs: input_count,
            output_entries: out_entries,
            dropped_tombstones,
            policy: self.policy.as_str().to_string(),
            timestamp_ms: now_ms(),
        });

        let next_threshold = self.l0_threshold * self.level_multiplier.pow((level + 1) as u32);
        if self.levels[level + 1].len() >= next_threshold && level + 2 < MAX_LEVELS {
            self.compact_level(level + 1)?;
        }

        Ok(true)
    }

    /// Lightweight deterministic CRC32 Merkle digest over the live keyspace.
    pub fn merkle_digest(&self) -> u32 {
        let mut hasher = crc32fast::Hasher::new();
        if let Ok(entries) = self.scan("", 10_000) {
            for (k, v) in entries {
                hasher.update(k.as_bytes());
                hasher.update(b"=");
                hasher.update(v.as_bytes());
                hasher.update(b";");
            }
        }
        hasher.finalize()
    }

    pub fn sstable_count(&self) -> usize {
        self.levels.iter().map(|l| l.len()).sum()
    }

    pub fn total_disk_bytes(&self) -> u64 {
        self.levels
            .iter()
            .flat_map(|l| l.iter())
            .map(|m| m.size_bytes)
            .sum::<u64>()
            + self.wal.bytes_written()
    }

    pub fn key_count(&self) -> usize {
        self.scan("", 100_000).map(|v| v.len()).unwrap_or(0)
    }

    fn push_wal_history(&mut self, rec: WalRecord) {
        if self.wal_history.len() >= MAX_WAL_HISTORY {
            self.wal_history.pop_front();
        }
        self.wal_history.push_back(rec);
    }

    fn push_event(&mut self, ev: CompactionEvent) {
        if self.compaction_events.len() >= MAX_EVENTS {
            self.compaction_events.pop_front();
        }
        self.compaction_events.push_back(ev);
    }
}

pub fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}
