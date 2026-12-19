use crate::config::CompactionPolicy;
use crate::error::Result;
use crate::lsm::{now_ms, LsmEngine};
use serde::{Deserialize, Serialize};
use std::collections::VecDeque;
use std::path::Path;
use std::sync::Arc;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::Mutex;

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum WireMessage {
    Put {
        key: String,
        value: String,
        timestamp: u64,
        origin: String,
    },
    Delete {
        key: String,
        timestamp: u64,
        origin: String,
    },
    Get {
        key: String,
    },
    Ping {
        node_id: String,
        merkle: u32,
    },
    SyncRequest {
        node_id: String,
    },
    Ok {
        value: Option<String>,
        merkle: u32,
    },
    SyncDump {
        entries: Vec<(String, String)>,
        merkle: u32,
    },
    Error {
        message: String,
    },
}

#[derive(Debug, Clone)]
pub struct PeerStatus {
    pub id: String,
    pub addr: String,
    pub alive: bool,
    pub partitioned: bool,
    pub rtt_ms: u64,
    pub merkle: u32,
    pub key_count: usize,
    pub last_sync_ms: u64,
}

#[derive(Debug, Clone)]
pub struct ClusterLogEntry {
    pub timestamp_ms: u64,
    pub message: String,
}

/// Real-time replicated 3-node local cluster mesh for interactive TUI visualization
/// and anti-entropy Merkle sync testing.
pub struct ClusterMesh {
    pub nodes: Vec<LsmEngine>,
    pub peer_status: Vec<PeerStatus>,
    pub logs: VecDeque<ClusterLogEntry>,
    pub replicated_ops: u64,
    pub sync_rounds: u64,
}

impl ClusterMesh {
    pub fn open_demo(base_dir: impl AsRef<Path>, memtable_max_bytes: usize, policy: CompactionPolicy) -> Result<Self> {
        let base_dir = base_dir.as_ref();
        let specs = [
            ("node-a", "127.0.0.1:7441", 1u64),
            ("node-b", "127.0.0.1:7442", 4u64),
            ("node-c", "127.0.0.1:7443", 9u64),
        ];

        let mut nodes = Vec::new();
        let mut peer_status = Vec::new();
        for (id, addr, rtt) in specs {
            let dir = base_dir.join(id);
            let engine = LsmEngine::open(id, dir, memtable_max_bytes, 4, 4, policy)?;
            let merkle = engine.merkle_digest();
            let key_count = engine.key_count();
            peer_status.push(PeerStatus {
                id: id.to_string(),
                addr: addr.to_string(),
                alive: true,
                partitioned: false,
                rtt_ms: rtt,
                merkle,
                key_count,
                last_sync_ms: now_ms(),
            });
            nodes.push(engine);
        }

        let mut mesh = Self {
            nodes,
            peer_status,
            logs: VecDeque::with_capacity(64),
            replicated_ops: 0,
            sync_rounds: 0,
        };
        mesh.log("cluster mesh online (3 nodes: node-a, node-b, node-c)");
        Ok(mesh)
    }

    pub fn primary_mut(&mut self) -> &mut LsmEngine {
        &mut self.nodes[0]
    }

    pub fn primary(&self) -> &LsmEngine {
        &self.nodes[0]
    }

    pub fn put_replicated(&mut self, key: &str, value: &str) -> Result<()> {
        let ts = now_ms();
        let origin = self.nodes[0].node_id.clone();
        self.nodes[0].put(key, value)?;
        self.replicate_from(0, key, Some(value), ts, &origin)?;
        self.refresh_status();
        Ok(())
    }

    pub fn delete_replicated(&mut self, key: &str) -> Result<()> {
        let ts = now_ms();
        let origin = self.nodes[0].node_id.clone();
        self.nodes[0].delete(key)?;
        self.replicate_from(0, key, None, ts, &origin)?;
        self.refresh_status();
        Ok(())
    }

    fn replicate_from(
        &mut self,
        source_idx: usize,
        key: &str,
        value: Option<&str>,
        timestamp: u64,
        origin: &str,
    ) -> Result<()> {
        for idx in 0..self.nodes.len() {
            if idx == source_idx {
                continue;
            }
            if !self.peer_status[idx].alive || self.peer_status[idx].partitioned {
                continue;
            }
            if self.nodes[idx].apply_replicated(
                key.to_string(),
                value.map(|s| s.to_string()),
                timestamp,
                origin.to_string(),
            )? {
                self.replicated_ops += 1;
            }
        }
        Ok(())
    }

    pub fn toggle_partition(&mut self, idx: usize) {
        if idx == 0 || idx >= self.peer_status.len() {
            return;
        }
        self.peer_status[idx].partitioned = !self.peer_status[idx].partitioned;
        let state = if self.peer_status[idx].partitioned {
            "PARTITIONED"
        } else {
            "HEALED"
        };
        let id = self.peer_status[idx].id.clone();
        self.log(format!("link node-a <-> {id} is now {state}"));
    }

    /// Runs a Merkle-digest anti-entropy sync from node-a to all reachable peers.
    pub fn anti_entropy_sync(&mut self) -> Result<usize> {
        let primary_merkle = self.nodes[0].merkle_digest();
        let primary_entries = self.nodes[0].scan("", 10_000)?;
        let ts = now_ms();
        let mut repaired = 0usize;

        for idx in 1..self.nodes.len() {
            if !self.peer_status[idx].alive || self.peer_status[idx].partitioned {
                continue;
            }
            let peer_merkle = self.nodes[idx].merkle_digest();
            if peer_merkle != primary_merkle {
                for (k, v) in &primary_entries {
                    if self.nodes[idx].apply_replicated(
                        k.clone(),
                        Some(v.clone()),
                        ts,
                        "node-a".to_string(),
                    )? {
                        repaired += 1;
                    }
                }
                let id = self.peer_status[idx].id.clone();
                self.log(format!(
                    "merkle anti-entropy synced {id} ({peer_merkle:#010x} -> {primary_merkle:#010x})"
                ));
            }
            self.peer_status[idx].last_sync_ms = ts;
        }
        self.sync_rounds += 1;
        self.refresh_status();
        Ok(repaired)
    }

    pub fn set_policy(&mut self, policy: CompactionPolicy) {
        for n in &mut self.nodes {
            n.policy = policy;
        }
        self.log(format!("compaction policy switched to '{}'", policy.as_str()));
    }

    pub fn refresh_status(&mut self) {
        for idx in 0..self.nodes.len() {
            self.peer_status[idx].merkle = self.nodes[idx].merkle_digest();
            self.peer_status[idx].key_count = self.nodes[idx].key_count();
        }
    }

    pub fn log(&mut self, msg: impl Into<String>) {
        if self.logs.len() >= 64 {
            self.logs.pop_front();
        }
        self.logs.push_back(ClusterLogEntry {
            timestamp_ms: now_ms(),
            message: msg.into(),
        });
    }
}

/// Runs a real TCP JSON-line server backed by `LsmEngine`.
pub async fn run_tcp_server(listen_addr: &str, engine: Arc<Mutex<LsmEngine>>) -> Result<()> {
    let listener = TcpListener::bind(listen_addr).await?;
    println!("fluxlsm TCP server listening on {listen_addr}");

    loop {
        let (socket, addr) = listener.accept().await?;
        let eng = Arc::clone(&engine);
        tokio::spawn(async move {
            if let Err(err) = handle_client(socket, eng).await {
                eprintln!("[{addr}] client error: {err}");
            }
        });
    }
}

async fn handle_client(stream: TcpStream, engine: Arc<Mutex<LsmEngine>>) -> Result<()> {
    let (reader, mut writer) = stream.into_split();
    let mut lines = BufReader::new(reader).lines();

    while let Some(line) = lines.next_line().await? {
        if line.trim().is_empty() {
            continue;
        }
        let resp = match serde_json::from_str::<WireMessage>(&line) {
            Ok(WireMessage::Put {
                key,
                value,
                timestamp,
                origin,
            }) => {
                let mut e = engine.lock().await;
                match e.apply_replicated(key, Some(value), timestamp, origin) {
                    Ok(_) => WireMessage::Ok {
                        value: None,
                        merkle: e.merkle_digest(),
                    },
                    Err(err) => WireMessage::Error {
                        message: err.to_string(),
                    },
                }
            }
            Ok(WireMessage::Delete {
                key,
                timestamp,
                origin,
            }) => {
                let mut e = engine.lock().await;
                match e.apply_replicated(key, None, timestamp, origin) {
                    Ok(_) => WireMessage::Ok {
                        value: None,
                        merkle: e.merkle_digest(),
                    },
                    Err(err) => WireMessage::Error {
                        message: err.to_string(),
                    },
                }
            }
            Ok(WireMessage::Get { key }) => {
                let mut e = engine.lock().await;
                match e.get(&key) {
                    Ok(value) => WireMessage::Ok {
                        value,
                        merkle: e.merkle_digest(),
                    },
                    Err(err) => WireMessage::Error {
                        message: err.to_string(),
                    },
                }
            }
            Ok(WireMessage::Ping { .. }) => {
                let e = engine.lock().await;
                WireMessage::Ok {
                    value: Some("pong".to_string()),
                    merkle: e.merkle_digest(),
                }
            }
            Ok(WireMessage::SyncRequest { .. }) => {
                let e = engine.lock().await;
                let entries = e.scan("", 10_000).unwrap_or_default();
                WireMessage::SyncDump {
                    entries,
                    merkle: e.merkle_digest(),
                }
            }
            Ok(_) => WireMessage::Error {
                message: "unexpected response message from client".to_string(),
            },
            Err(err) => WireMessage::Error {
                message: format!("invalid JSON message: {err}"),
            },
        };
        let mut out = serde_json::to_vec(&resp)?;
        out.push(b'\n');
        writer.write_all(&out).await?;
    }
    Ok(())
}
