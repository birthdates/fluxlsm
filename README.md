# ⚡ FluxLSM

[![CI & Release](https://github.com/birthdates/fluxlsm/actions/workflows/ci.yml/badge.svg)](https://github.com/birthdates/fluxlsm/actions/workflows/ci.yml)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)

A **C++20 LSM-tree key-value storage engine** with **live compaction & WAL visualizers**, built around **local-first sync and CRDTs** (Hybrid Logical Clocks, Last-Write-Wins Element-Registers, and Merkle-tree anti-entropy diffing).

![FluxLSM Terminal Preview](assets/preview.svg)

## Why I built this

Most toy key-value stores stop at an in-memory map or a single-node log. I wanted to build a storage engine where you can *see* the entire write path in real time—CRC32-framed WAL appends, MemTable flushes, leveled SSTable compaction with Bloom filters and tombstone garbage collection—and immediately test how local-first replicas diverge during network partitions and converge cleanly via HLC-ordered LWW-CRDTs and Merkle bucket diffing.

## Features

| Category | Capability |
|---|---|
| **Storage Engine** | Leveled LSM-tree (`L0..Ln`), MemTable with byte-size flush threshold, immutable on-disk SSTables with binary index block and 24-byte footer |
| **Durability** | Write-Ahead Log (WAL) with `FLWA` magic header, CRC32 payload checksums, crash-safe tail recovery, and truncation on checkpoint |
| **Read Acceleration** | Per-SSTable Bloom filters for fast negative lookups and `O(log N)` binary search over the SSTable index block |
| **Local-First & CRDTs** | Hybrid Logical Clocks (`physical_ms:logical@node_id`), LWW-Element-Register merge semantics with tombstones |
| **Anti-Entropy Sync** | 16-bucket commutative Merkle hash tree for delta-state replica sync across a 3-node cluster (`edge-nyc`, `edge-fra`, `edge-hnd`) with live partition/heal toggling |
| **Interactive TUI** | 5 tabbed views (`Dashboard`, `LSM Levels`, `WAL Stream`, `Sync & CRDT`, `Console`), `?` help overlay, `u`/`r` undo/redo, 5 color themes (`catppuccin`, `dracula`, `nord`, `solarized`, `mono`), and persistent config |
| **Scripting** | Built-in `.flx` command script runner (`PUT`, `GET`, `DEL`, `NODE`, `FLUSH`, `COMPACT`, `SYNC`, `PARTITION`, `MERKLE`, `STATS`, `UNDO`, `REDO`) |

## Quick Start

```bash
git clone https://github.com/birthdates/fluxlsm.git
cd fluxlsm

# Build & launch interactive demo (preloaded 3-node cluster with partition + LWW conflict)
make demo

# Run unit tests
make test

# Run benchmarks
make bench

# Run a sample local-first sync script
./build/fluxlsm --demo --script examples/demo_sync.flx
```

### CMake Build (macOS / Linux / Windows)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Benchmarks

Measured locally with `./build/fluxlsm_bench` (Apple Silicon, `clang++ -std=c++20 -O2`, 5,000 keys, 64 KB MemTable flush threshold):

| Workload | Time (ms) | Throughput | Notes |
|---|---:|---:|---|
| Writes (`WAL + SST + Auto-Compact`) | 85.4 ms | **58,572 ops/sec** | 6 flushes, 1 compaction, 3 SSTables |
| Point `GET` (5,000 hits) | 77.5 ms | **64,549 ops/sec** | Across MemTable + SSTable index |
| Negative `GET` (5,000 misses) | 0.3 ms | **17.7M ops/sec** | 1,306 Bloom filter skips |

## License

GNU General Public License v3.0 — see [LICENSE](LICENSE).
