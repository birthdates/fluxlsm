# fluxlsm

[![CI](https://github.com/liam/fluxlsm/actions/workflows/ci.yml/badge.svg)](https://github.com/liam/fluxlsm/actions/workflows/ci.yml)
![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue.svg)
![Rust](https://img.shields.io/badge/rust-stable-orange.svg)

A **multi-node, real-time replicated LSM-tree key-value storage engine** in Rust with **live compaction, WAL integrity, and cluster anti-entropy visualizers** in a rich interactive TUI.

```text
╭─ fluxlsm v0.1.0  |  policy:leveled  |  theme:ocean  |  merkle:0x8a4f1c2e ────────╮
│ 1 Overview   2 LSM Tree   3 WAL   4 Cluster   5 Explorer                          │
╰───────────────────────────────────────────────────────────────────────────────────╯
╭─ Active MemTable ─────────────────────────────────────────────────────────────────╮
│ ████████████████████░░░░░░░░░░░░░░░░  1,408 / 2,048 bytes (28 live entries)       │
╰───────────────────────────────────────────────────────────────────────────────────╯
╭─ Write Throughput Sparkline ───────────╮╭─ Engine Metrics ────────────────────────╮
│ ▁▂▃▅▆▄▇█▆▅▃▅▇▆▄▃▅▆▇▅▄▃▂▅▇█▇▆▅▃▂▅▆▇▅   ││ Total Keys:    96   | SSTables: 5       │
│                                        ││ Puts / Dels:   142 / 14 | Gets: 312     │
│                                        ││ Flushes:       6    | Compactions: 2    │
│                                        ││ Bloom Skips:   184  | Disk: 18.4 KB     │
│                                        ││ Repl Ops:      284  | Sync Rounds: 9    │
╰────────────────────────────────────────╯╰─────────────────────────────────────────╯
```

## Why I built this

Most toy key-value stores hide the most interesting parts of a storage engine behind black-box benchmarks. I built **fluxlsm** to make the internals of an LSM-tree—MemTable flushes, CRC32-verified Write-Ahead Logs, SSTable compaction policies, Bloom filter skips, and real-time multi-node Merkle anti-entropy sync—**visible, tactile, and interactive** from the first second you launch it.

## Features

| Feature | Description |
| :--- | :--- |
| **Persistent LSM-Tree** | Ordered MemTable (`BTreeMap`), immutable SSTables with Bloom filters, sparse min/max bounds, block CRC32 checksums, and tombstones. |
| **Write-Ahead Log (WAL)** | Append-only JSON-line WAL with per-record CRC32 verification and automatic crash recovery on startup. |
| **Compaction Policies** | Switch live between `leveled`, `tiered` (size-tiered), and `fifo` compaction (`m` key or `:policy <name>`). |
| **Real-Time Replication** | 3-node local cluster mesh with LWW (Last-Write-Wins) conflict resolution, plus a real async TCP JSON-line server (`fluxlsm server`). |
| **Network Partition & Sync** | Simulate partitions on `node-b` (`p`) and `node-c` (`o`), watch Merkle digests diverge, then heal and repair via anti-entropy sync (`s`). |
| **Interactive TUI** | 5 tabbed views (`Overview`, `LSM Tree`, `WAL`, `Cluster`, `Explorer`), mouse tab clicking, `?` help overlay, live REPL (`:`), undo/redo (`u`/`r`), and 4 persisted TOML themes (`ocean`, `amber`, `nord`, `solarized`). |

## Quick Start

```bash
# Launch the interactive TUI with preloaded demo state
make run

# Or run the headless partition & Merkle anti-entropy demo
make demo

# Run the real TCP server
cargo run -- server --listen 127.0.0.1:7441

# Run unit & integration tests
make test

# Run reproducible benchmarks
make bench
```

## Benchmarks

Reproducible locally with `cargo run -- bench --ops 1000` (measured on dev build):

```text
=== fluxlsm benchmark (1000 ops) ===
Sequential Writes :      15258 ops/s
Point Reads       :        478 ops/s
Range Scan (100)  :      3.331 ms
SSTables Created  :          2
Compactions Run   :          2
Disk Footprint    :      129.2 KB
```

## License

Licensed under the [GNU General Public License v3.0](LICENSE).
