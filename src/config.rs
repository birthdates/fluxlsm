use crate::error::Result;
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::Path;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum CompactionPolicy {
    Leveled,
    Tiered,
    Fifo,
}

impl CompactionPolicy {
    pub fn as_str(&self) -> &'static str {
        match self {
            CompactionPolicy::Leveled => "leveled",
            CompactionPolicy::Tiered => "tiered",
            CompactionPolicy::Fifo => "fifo",
        }
    }

    pub fn next(&self) -> Self {
        match self {
            CompactionPolicy::Leveled => CompactionPolicy::Tiered,
            CompactionPolicy::Tiered => CompactionPolicy::Fifo,
            CompactionPolicy::Fifo => CompactionPolicy::Leveled,
        }
    }

    pub fn from_name(s: &str) -> Option<Self> {
        match s.to_lowercase().as_str() {
            "leveled" | "level" => Some(CompactionPolicy::Leveled),
            "tiered" | "size-tiered" | "stcs" => Some(CompactionPolicy::Tiered),
            "fifo" => Some(CompactionPolicy::Fifo),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ThemeName {
    Ocean,
    Amber,
    Nord,
    Solarized,
}

impl ThemeName {
    pub fn as_str(&self) -> &'static str {
        match self {
            ThemeName::Ocean => "ocean",
            ThemeName::Amber => "amber",
            ThemeName::Nord => "nord",
            ThemeName::Solarized => "solarized",
        }
    }

    pub fn next(&self) -> Self {
        match self {
            ThemeName::Ocean => ThemeName::Amber,
            ThemeName::Amber => ThemeName::Nord,
            ThemeName::Nord => ThemeName::Solarized,
            ThemeName::Solarized => ThemeName::Ocean,
        }
    }

    pub fn from_name(s: &str) -> Option<Self> {
        match s.to_lowercase().as_str() {
            "ocean" => Some(ThemeName::Ocean),
            "amber" => Some(ThemeName::Amber),
            "nord" => Some(ThemeName::Nord),
            "solarized" => Some(ThemeName::Solarized),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Config {
    pub node_id: String,
    pub data_dir: String,
    pub listen_addr: String,
    pub peers: Vec<String>,
    pub memtable_max_bytes: usize,
    pub l0_compaction_threshold: usize,
    pub level_multiplier: usize,
    pub compaction_policy: CompactionPolicy,
    pub theme: ThemeName,
    pub auto_traffic: bool,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            node_id: "node-a".to_string(),
            data_dir: "./data/fluxlsm".to_string(),
            listen_addr: "127.0.0.1:7441".to_string(),
            peers: Vec::new(),
            memtable_max_bytes: 2048,
            l0_compaction_threshold: 4,
            level_multiplier: 4,
            compaction_policy: CompactionPolicy::Leveled,
            theme: ThemeName::Ocean,
            auto_traffic: true,
        }
    }
}

impl Config {
    pub fn load_or_default(path: &Path) -> Result<Self> {
        if path.exists() {
            let raw = fs::read_to_string(path)?;
            let cfg: Config = toml::from_str(&raw)?;
            Ok(cfg)
        } else {
            Ok(Self::default())
        }
    }

    pub fn save(&self, path: &Path) -> Result<()> {
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent)?;
        }
        let raw = toml::to_string_pretty(self)?;
        fs::write(path, raw)?;
        Ok(())
    }
}
