use thiserror::Error;

#[derive(Error, Debug)]
pub enum FluxError {
    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),

    #[error("Serialization error: {0}")]
    SerdeJson(#[from] serde_json::Error),

    #[error("Config parse error: {0}")]
    TomlDecode(#[from] toml::de::Error),

    #[error("Config encode error: {0}")]
    TomlEncode(#[from] toml::ser::Error),

    #[error("Corrupt WAL record at offset {offset}: expected CRC {expected:#010x}, got {actual:#010x}")]
    CorruptWal {
        offset: u64,
        expected: u32,
        actual: u32,
    },

    #[error("Corrupt SSTable {path}: {reason}")]
    CorruptSstable { path: String, reason: String },

    #[error("Invalid command: {0}")]
    InvalidCommand(String),

    #[error("Network error: {0}")]
    Network(String),
}

pub type Result<T> = std::result::Result<T, FluxError>;
